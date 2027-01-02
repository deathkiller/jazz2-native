#include "MpLevelHandler.h"
#include "AdminClient.h"
#include "AdminCommands.h"

#if defined(WITH_MULTIPLAYER)

#include "MutatorCatalog.h"
#include "PacketTypes.h"
#include "PlaylistPresets.h"
#include "RaceRouteGenerator.h"
#include "ServerOptions.h"
#include "SpectatorCamera.h"
#include "WebhookClient.h"
#include "../ContentResolver.h"
#include "../PreferencesCache.h"
#include "../Formats/LevelTextsChunk.h"
#include "../UI/InGameConsole.h"
#include "../UI/Multiplayer/MpHUD.h"
#include "../UI/Multiplayer/MpInGameCanvasLayer.h"
#include "../UI/Multiplayer/MpInGameLobby.h"

#if defined(WITH_ANGELSCRIPT)
#	include "../Scripting/LevelScriptLoader.h"
#	include "../Scripting/Legacy/Internal.h"
#endif

#if defined(WITH_LEVEL_PACKS)
#	include "../LevelPacks/LevelPackLibrary.h"
#	include <Threading/Thread.h>
#endif

#include "../../nCine/Application.h"
#include "../../nCine/Base/FrameStatistics.h"
#include "../../nCine/Base/Random.h"
#include "../../nCine/Primitives/Half.h"

#include "../Actors/Player.h"
#include "../Actors/Multiplayer/LocalPlayerOnServer.h"
#include "../Actors/Multiplayer/RemotablePlayer.h"
#include "../Actors/Multiplayer/RemotePlayerOnServer.h"
#include "../Actors/Multiplayer/RemoteActor.h"
#include "../Actors/Multiplayer/Flag.h"
#include "../Actors/Multiplayer/CtfBase.h"
#include "../Actors/Multiplayer/GameModeObjectActor.h"

#include "../Actors/Collectibles/CollectibleBase.h"
#include "../Actors/Enemies/Bosses/BossBase.h"
#include "../Actors/Environment/AmbientSound.h"
#include "../Actors/Environment/AirboardGenerator.h"
#include "../Actors/Environment/Cheshire.h"
#include "../Actors/Environment/SteamNote.h"
#include "../Actors/Environment/SwingingVine.h"
#include "../Actors/Solid/Bridge.h"
#include "../Actors/Solid/MovingPlatform.h"
#include "../Actors/Solid/PinballBumper.h"
#include "../Actors/Solid/PinballPaddle.h"
#include "../Actors/Solid/Pole.h"
#include "../Actors/Solid/SpikeBall.h"
#include "../Actors/Weapons/ElectroShot.h"
#include "../Actors/Weapons/ShotBase.h"
#include "../Actors/Weapons/TNT.h"

#include <cstring>
#include <float.h>
#include <queue>

#include <Containers/DateTime.h>
#include <Containers/StaticArray.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Core/I18n.h>
#include <IO/MemoryStream.h>
#include <IO/Compression/DeflateStream.h>
#include <Utf8.h>

using namespace Death::IO::Compression;
using namespace Death::Threading;
using namespace nCine;
using namespace Jazz2::Actors::Multiplayer;
using namespace Jazz2::Multiplayer::GameModes;

namespace Jazz2::Multiplayer
{
	// The first 15 positions are awarded with points
	static const std::uint32_t PointsPerPosition[] = {
		20, 17, 15, 13, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1
	};

	// The modes from Roast Tag on keep their score in MpPlayerState::ModePoints
	static constexpr bool IsCustomGameMode(MpGameMode mode)
	{
		return (mode >= MpGameMode::RoastTag);
	}

	static void WriteCarryOver(MemoryStream& packet, const PlayerCarryOver& c)
	{
		packet.WriteValue<std::uint8_t>((std::uint8_t)c.CurrentWeapon);
		packet.WriteValueAsLE<std::uint16_t>(c.Lives);
		packet.WriteValue<std::uint8_t>(c.FoodEaten);
		packet.WriteValue<std::uint8_t>(c.FireTicks);
		packet.WriteValue<std::uint8_t>((std::uint8_t)c.Shield);
		packet.WriteValue<std::uint8_t>(c.Bird);
		packet.WriteValueAsLE<float>(c.ShieldTime);
		packet.WriteVariableInt32(c.Score);
		for (std::int32_t i = 0; i < 4; i++) {
			packet.WriteVariableInt32(c.Gems[i]);
		}
		for (std::int32_t i = 0; i < PlayerCarryOver::WeaponCount; i++) {
			packet.WriteValueAsLE<std::uint16_t>(c.Ammo[i]);
		}
		for (std::int32_t i = 0; i < PlayerCarryOver::WeaponCount; i++) {
			packet.WriteValue<std::uint8_t>(c.WeaponUpgrades[i]);
		}
	}

	// Reads a string of a length the other side sent, a packet that ends earlier gives a shorter one
	static String ReadString(MemoryStream& packet, std::uint32_t length)
	{
		String result{NoInit, (std::size_t)std::min<std::int64_t>(length, packet.GetSize() - packet.GetPosition())};
		packet.Read(result.data(), (std::int64_t)result.size());
		return result;
	}

	static PlayerCarryOver ReadCarryOver(MemoryStream& packet, PlayerType type)
	{
		PlayerCarryOver c;
		c.Type = type;
		std::uint8_t currentWeapon = packet.ReadValue<std::uint8_t>();
		c.CurrentWeapon = (currentWeapon < (std::uint8_t)WeaponType::Count ? (WeaponType)currentWeapon : WeaponType::Blaster);
		c.Lives = packet.ReadValueAsLE<std::uint16_t>();
		c.FoodEaten = packet.ReadValue<std::uint8_t>();
		c.FireTicks = packet.ReadValue<std::uint8_t>();
		std::uint8_t shield = packet.ReadValue<std::uint8_t>();
		c.Shield = (shield < (std::uint8_t)ShieldType::Count ? (ShieldType)shield : ShieldType::None);
		c.Bird = packet.ReadValue<std::uint8_t>();
		c.ShieldTime = packet.ReadValueAsLE<float>();
		c.Score = packet.ReadVariableInt32();
		for (std::int32_t i = 0; i < 4; i++) {
			c.Gems[i] = packet.ReadVariableInt32();
		}
		for (std::int32_t i = 0; i < PlayerCarryOver::WeaponCount; i++) {
			c.Ammo[i] = packet.ReadValueAsLE<std::uint16_t>();
		}
		for (std::int32_t i = 0; i < PlayerCarryOver::WeaponCount; i++) {
			c.WeaponUpgrades[i] = packet.ReadValue<std::uint8_t>();
		}
		return c;
	}

	// A remote actor runs none of the object's logic, so the lights it emits have to be described to it. They are
	// encoded as offsets from the object's own position, which means an object carrying a steady light costs
	// nothing at all while it moves. The quantization is deliberately coarse: the encoded bytes are what decides
	// whether an update is sent, so a light nobody could tell apart from the previous one must not cost anything.
	static constexpr std::uint32_t MaxRemotedLights = 16;
	// No level gets further, the time has no precision left there, and swinging vines count every tick since the beginning
	static constexpr std::uint32_t MaxElapsedFrames = 1 << 24;
	static constexpr std::uint32_t MaxRemotedLightsSize = 1 + MaxRemotedLights * 12;
	// Set in the near radius of a ring light, whose ring radius then follows the far radius - a radius is never
	// anywhere near this large, so a point light keeps its 10 bytes and only a ring pays for the extra two
	static constexpr std::uint16_t RemotedLightRingFlag = 0x8000;
	// Set in the number of lights if a level script gave the object the swarm of an illuminated collectible, which the
	// clients make themselves
	static constexpr std::uint8_t RemotedLightSwarmFlag = 0x80;

	static void AppendUint16(SmallVectorImpl<std::uint8_t>& target, std::uint16_t value)
	{
		target.push_back((std::uint8_t)(value & 0xFF));
		target.push_back((std::uint8_t)(value >> 8));
	}

	static bool HasScriptLightSwarm(Actors::ActorBase* actor)
	{
#if defined(WITH_ANGELSCRIPT)
		if (Actors::IActorUpdateOverride* updateOverride = actor->GetUpdateOverride()) {
			return updateOverride->IsIlluminated();
		}
#endif
		return false;
	}

	static void EncodeRemotedLights(SmallVectorImpl<std::uint8_t>& target, Vector2f origin, ArrayView<const LightEmitter> lights, bool hasSwarm)
	{
		std::uint32_t total = (std::uint32_t)lights.size();
		std::uint32_t count = std::min<std::uint32_t>(total, MaxRemotedLights);

		target.clear();
		target.push_back((std::uint8_t)(count | (hasSwarm ? RemotedLightSwarmFlag : 0)));

		for (std::uint32_t i = 0; i < count; i++) {
			// The lights are picked evenly across the whole list, so an object emitting more of them than fit in
			// a single update keeps its shape - a chain of lights stays a chain, only a sparser one
			const LightEmitter& light = lights[i * total / count];

			const std::uint16_t ringRadius = (std::uint16_t)std::clamp(light.RingRadius, 0.0f, 65535.0f);
			std::uint16_t radiusNear = (std::uint16_t)std::clamp(light.RadiusNear, 0.0f, (float)(RemotedLightRingFlag - 1));
			if (ringRadius != 0) {
				radiusNear |= RemotedLightRingFlag;
			}

			AppendUint16(target, (std::uint16_t)(std::int16_t)std::clamp(light.Pos.X - origin.X, -32768.0f, 32767.0f));
			AppendUint16(target, (std::uint16_t)(std::int16_t)std::clamp(light.Pos.Y - origin.Y, -32768.0f, 32767.0f));
			target.push_back((std::uint8_t)(std::clamp(light.Intensity, 0.0f, 1.0f) * 255.0f));
			target.push_back((std::uint8_t)(std::clamp(light.Brightness, 0.0f, 1.0f) * 255.0f));
			AppendUint16(target, radiusNear);
			AppendUint16(target, (std::uint16_t)std::clamp(light.RadiusFar, 0.0f, 65535.0f));
			if (ringRadius != 0) {
				AppendUint16(target, ringRadius);
			}
		}
	}

	// Returns `false` on a malformed block, which leaves the stream mid-packet - the caller must stop reading
	static bool DecodeRemotedLights(Stream& packet, SmallVectorImpl<LightEmitter>& lights, bool& hasSwarm)
	{
		std::uint32_t count = packet.ReadValue<std::uint8_t>();
		hasSwarm = ((count & RemotedLightSwarmFlag) != 0);
		count &= ~std::uint32_t(RemotedLightSwarmFlag);
		if DEATH_UNLIKELY(count > MaxRemotedLights) {
			return false;
		}

		lights.clear();
		lights.reserve(count);

		for (std::uint32_t i = 0; i < count; i++) {
			auto& light = lights.emplace_back();
			light.Pos.X = (float)(std::int16_t)packet.ReadValueAsLE<std::uint16_t>();
			light.Pos.Y = (float)(std::int16_t)packet.ReadValueAsLE<std::uint16_t>();
			light.Intensity = packet.ReadValue<std::uint8_t>() / 255.0f;
			light.Brightness = packet.ReadValue<std::uint8_t>() / 255.0f;
			const std::uint16_t radiusNear = packet.ReadValueAsLE<std::uint16_t>();
			light.RadiusNear = (float)(radiusNear & ~RemotedLightRingFlag);
			light.RadiusFar = (float)packet.ReadValueAsLE<std::uint16_t>();
			if (radiusNear & RemotedLightRingFlag) {
				light.RingRadius = (float)packet.ReadValueAsLE<std::uint16_t>();
			}
		}

		return true;
	}

	struct TileCoordHash {
#if defined(DEATH_TARGET_32BIT)
		using IntHash = xxHash32Func<std::int32_t>;
#else
		using IntHash = xxHash64Func<std::int32_t>;
#endif

		std::size_t operator()(const Vector2i& coord) const {
			return IntHash()(coord.X) ^ (IntHash()(coord.Y) << 1);
		}
	};


	// TODO: levelState is unused, it needs to be set after LevelState::InitialUpdatePending is processed
	MpLevelHandler::MpLevelHandler(IRootController* root, NetworkManager* networkManager, MpLevelHandler::LevelState levelState)
		: LevelHandler(root), _networkManager(networkManager), _updateTimeLeft(1.0f), _gameTimeLeft(0.0f),
			_levelState(LevelState::InitialUpdatePending), _relevanceScale(1.0f, 1.0f), _forceResyncPending(true), _enableSpawning(true), _enqueuedPlaylistChange(false), _lastSpawnedActorId(-1), _spectateFollowActorId(SpectateFreeCamera), _spectateFocusActorId(SpectateFreeCamera), _waitingForPlayerCount(0),
			_lastUpdated(0), _isHandlingDelayedPacket(false), _delaysPackets(false), _lastSpectatedUpdate(0), _lastObjectDrawsUpdate(0), _lastSentPressedActions(0), _serverTriggersTick(-1), _serverTriggersInTick(0), _suppressRemoting(false), _ignorePackets(std::make_shared<std::atomic<bool>>(false)), _changingCharacterInLobby(false),
			_controllableExternal(true), _autoWeightTreasure(false), _autoTreasureTarget(0), _activePoll(VoteType::None), _activePollTimeLeft(0.0f), _recalcPositionInRoundTime(0.0f),
			_overtimeTimeLeft(0.0f), _overtimeStarted(false), _raceFinishedCount(0), _roundStartedFrames(0.0f),
			_limitCameraLeft(0), _limitCameraWidth(0), _totalTreasureCount(0), _raceCheckpointsOrdered(false), _trackCheckpointsBuilt(false), _ctfCaptures{}, _teamScoreChanges{}, _teamKills{}, _lastGameModeObjectId(0), _overtimeScoreCap(0), _localClientID(0), _levelNumber(0), _teamTriggerId(-1), _serverTriggerId(-1), _teamTriggerOnForBlue(false), _specialTriggersResolved(false), _killingPlayer(false), _silentKill(false), _modeOvertime(false), _scoreboardSyncTime(0.0f),
			_activeBossHealth(-1), _activeBossMaxHealth(0)
#if defined(DEATH_DEBUG)
			, _debugUpdateBytesPerSec(0.0f)
#endif
#if defined(DEATH_DEBUG) && defined(WITH_IMGUI)
			, _plotIndex(0), _actorsMaxCount(0.0f), _actorsCount{}, _remoteActorsCount{}, _remotingActorsCount{},
			_mirroredActorsCount{}, _updatePacketMaxSize(0.0f), _updatePacketSize{}, _compressedUpdatePacketSize{}
#endif
	{
#if defined(WITH_ADMIN_PANEL)
		_spectateWantedActorId = SpectateFreeCamera;
#endif
		NetworkState state = networkManager->GetState();
		_isServer = (state == NetworkState::Listening || state == NetworkState::Local);
		if (_isServer) {
			static std::uint32_t lastLevelNumber = 0;
			_levelNumber = ++lastLevelNumber;
		}
		// The session type never changes for the lifetime of the handler, so it's cached here - it gates all of the
		// outgoing packet construction below, which must not run at all in a local splitscreen session
		_isLocalSession = (state == NetworkState::Local);
	}

	MpLevelHandler::~MpLevelHandler()
	{
		// Players that hit each other lately hold each other by their shots (see BeforeActorDestroyed()), they would outlive
		// the level, which deletes their renderers
		for (auto& actor : _actors) {
			if (auto* player = runtime_cast<PlayerOnServer>(actor.get())) {
				player->_lastAttacker = nullptr;
			}
		}
	}

	bool MpLevelHandler::Initialize(const LevelInitialization& levelInit)
	{
		// Online sessions are never flagged as local; local splitscreen multiplayer is the only local session here
		DEATH_DEBUG_ASSERT(!levelInit.IsLocalSession || IsLocalSession());

		if (_isServer) {
			// The descriptors outlive the level, but a new level is a new round. A spectate mode the server forced in the
			// previous one (a finished race, a join in the middle of it) is over - it used to be carried over, so a racer
			// who finished stayed a spectator for good, and when that was everybody, the pre-game ended with no players
			// and waited for them forever. A spectate mode the player chose is kept. It's cleared before the base spawns
			// the local players below; the remote ones join later.
			for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
				if ((peerDesc->IsSpectating & SpectateMode::Mask) == SpectateMode::Forced) {
					peerDesc->IsSpectating = SpectateMode::None;
				}
				// Reset again when the round starts, but until then it would still rank the player as a finisher
				peerDesc->RaceFinishOrder = 0;
				// Measured in the previous level's time, which starts over now
				peerDesc->LapsElapsedFrames = 0.0f;
				if (peerDesc->RemotePeer) {
					// The peer is still in the previous level, so nothing this one makes as it loads (such as objects made by
					// its script) is for it until it's synchronized, and its player is gone with the previous level
					peerDesc->LevelState = PeerLevelState::ValidatingAssets;
					peerDesc->Player = nullptr;
				}
			}
		}

		_suppressRemoting = true;
		bool initialized = LevelHandler::Initialize(levelInit);
		_suppressRemoting = false;
		if (!initialized) {
			return false;
		}

		_levelMusicPath = _musicDefaultPath;

		if (_isServer) {
			// Only the server validates the assets of its peers, a client would only checksum its own copies for nothing,
			// and so would a local splitscreen session, which has no remote peers at all
			if (!IsLocalSession()) {
				InitializeRequiredAssets();
			}

			if (auto* administration = _networkManager->GetAdministration()) {
				administration->SetHost(this, weak_from_this());
			}

			// Reserve first 255 indices for players
			auto& serverConfig = _networkManager->GetServerConfiguration();
			_lastSpawnedActorId = UINT8_MAX;
			_autoWeightTreasure = (serverConfig.TotalTreasureCollected == 0);

#if defined(WITH_ANGELSCRIPT)
			// The objects the level script made as the level loaded (puppets), the clients get them as the ones made later
			if (!IsLocalSession() && _scripts != nullptr) {
				constexpr Actors::ActorState OfLevel = Actors::ActorState::IsCreatedFromEventMap | Actors::ActorState::IsFromGenerator;
				for (const auto& actor : _actors) {
					if (_scripts->HasObjectId(actor.get()) && (actor->GetState() & OfLevel) == Actors::ActorState::None &&
						runtime_cast<Actors::Player>(actor.get()) == nullptr && !_remotingActors.contains(actor.get())) {
						StartRemoting(actor.get(), true);
					}
				}
			}
#endif

			if (!IsLocalSession()) {
				// Local splitscreen players are spawned directly in SpawnPlayers() and have no asset-validation
				// handshake, so this remote-peer reset must not run (it would clear their just-set level state)
				for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
					peerDesc->LevelState = PeerLevelState::ValidatingAssets;
					peerDesc->LastUpdated = 0;
					// The suspicion is kept across levels (it decays on its own), only the movement history is from the old level
					peerDesc->AntiCheat.OnLevelChanged();
					if (peerDesc->RemotePeer) {
						peerDesc->Player = nullptr;
					}
				}
			}
		}

		if (!IsLocalSession()) {
			// A remote player can join with (or switch to) any character, so all of them are kept loaded to avoid
			// a hitch then. Local splitscreen players were already spawned with their metadata above, and loading
			// the characters nobody plays cost 3 MB of the GameCube's 24 MB - enough to run it out of memory.
			auto& resolver = ContentResolver::Get();
			resolver.PreloadMetadataAsync("Interactive/PlayerJazz"_s);
			resolver.PreloadMetadataAsync("Interactive/PlayerSpaz"_s);
			resolver.PreloadMetadataAsync("Interactive/PlayerLori"_s);
		}

		if (!ContentResolver::Get().IsHeadless()) {
			_inGameCanvasLayer = std::make_unique<UI::Multiplayer::MpInGameCanvasLayer>(this);
			_inGameCanvasLayer->SetParent(_rootNode.get());
			_inGameLobby = std::make_unique<UI::Multiplayer::MpInGameLobby>(this);
			_spectatorCamera = std::make_unique<SpectatorCamera>(*this);
			if (!_isServer) {
				ShowConnectionNotices();
			}
		}

		return true;
	}

	bool MpLevelHandler::Initialize(Stream& src)
	{
		// Restoring a resumable state - only local cooperative sessions are ever saved (see SerializeResumableToStream).
		// The base deserializes the level and players (the players are created as LocalPlayerOnServer via the overridden
		// CreateResumablePlayer); the multiplayer-specific setup is applied afterwards so the match runs like a fresh one.
		_suppressRemoting = true;
		bool initialized = LevelHandler::Initialize(src);
		_suppressRemoting = false;
		if (!initialized) {
			return false;
		}

		_lastSpawnedActorId = UINT8_MAX;

		auto& serverConfig = _networkManager->GetServerConfiguration();
		ApplyGameModeToAllPlayers(serverConfig.GameMode);

		if (!ContentResolver::Get().IsHeadless()) {
			_inGameCanvasLayer = std::make_unique<UI::Multiplayer::MpInGameCanvasLayer>(this);
			_inGameCanvasLayer->SetParent(_rootNode.get());
			_inGameLobby = std::make_unique<UI::Multiplayer::MpInGameLobby>(this);
			_spectatorCamera = std::make_unique<SpectatorCamera>(*this);
		}

		return true;
	}

	bool MpLevelHandler::IsLocalSession() const
	{
		return _isLocalSession;
	}

	bool MpLevelHandler::IsServer() const
	{
		return _isServer;
	}

	std::uint32_t MpLevelHandler::GetPlayerFurColor(const Actors::Player* player, std::uint32_t furColor) const
	{
		if (auto* mpPlayer = runtime_cast<MpPlayer>(player)) {
			if (auto peerDesc = mpPlayer->GetPeerDescriptor()) {
				return ColorizeFurForTeam(furColor, peerDesc->Team, peerDesc->ModeFlags);
			}
		}
		return furColor;
	}

	bool MpLevelHandler::IsPausable() const
	{
		// Online sessions can't pause, but local splitscreen multiplayer can (like single player / local co-op)
		return IsLocalSession();
	}

	bool MpLevelHandler::CanPlayersCollide() const
	{
		// Online sessions don't use the base Player-vs-Player bump path (which the local splitscreen handler enables);
		// player collisions are resolved server-side via PlayerOnServer and stacking via MpPlayer instead. Local
		// splitscreen has all players in the same simulation, so it uses the base bump path directly.
		return IsLocalSession();
	}

	bool MpLevelHandler::CanActivateSugarRush() const
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		return (serverConfig.GameMode == MpGameMode::Cooperation);
	}

	bool MpLevelHandler::CanEventDisappear(EventType eventType) const
	{
		if (eventType == EventType::Gem) {
			const auto& serverConfig = _networkManager->GetServerConfiguration();
			if (serverConfig.GameMode == MpGameMode::TreasureHunt || serverConfig.GameMode == MpGameMode::TeamTreasureHunt) {
				return false;
			}
		}

		return true;
	}

	float MpLevelHandler::GetShieldDurationScale() const
	{
		// As in the original, shields last half as long outside cooperation
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		return (serverConfig.GameMode == MpGameMode::Cooperation ? 1.0f : 0.5f);
	}

	bool MpLevelHandler::GetActiveBossHealth(std::int32_t& health, std::int32_t& maxHealth) const
	{
		if (_isServer) {
			return LevelHandler::GetActiveBossHealth(health, maxHealth);
		}

		// Clients never activate or own the boss actor (AreaActivateBoss is stripped from their event map), so the
		// boss health bar is driven purely by LevelPropertyType::BossHealth broadcasted by the server
		health = 0;
		maxHealth = 0;

		if (_activeBossMaxHealth <= 0) {
			return false;
		}

		health = _activeBossHealth;
		maxHealth = _activeBossMaxHealth;
		return true;
	}

	float MpLevelHandler::GetDefaultAmbientLight() const
	{
		// TODO: Remove this override
		return LevelHandler::GetDefaultAmbientLight();
	}

	void MpLevelHandler::SetAmbientLight(Actors::Player* player, float value)
	{
		// A LightAmbient tile re-applies the same value every frame the player stands on it, so only an actual change
		// is worth a packet
		bool changed = (player != nullptr && player->GetCurrentAmbientLight() != value);

		// Records the value on the player and updates its viewport; for a server-side shadow of a remote player there
		// is no viewport, so only the record is kept - which is what SetCheckpoint() later reads back
		LevelHandler::SetAmbientLight(player, value);

		// Push it to the owning client as well. A LightAmbient tile it walks over is applied locally too (that event
		// isn't stripped from the client event map), so this is usually a no-op confirmation - but it's the only way
		// a server-driven change reaches the client, e.g. restoring the checkpoint light after dying.
		if (changed) {
			HandlePlayerSetAmbientLight(player, value, /*applyNow:*/ true, /*asCheckpoint:*/ false);
		}
	}

	void MpLevelHandler::OnBeginFrame()
	{
		if (!_isServer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(LocalPeer);
			_delaysPackets = (peerDesc != nullptr && (peerDesc->IsSpectating & SpectateMode::Mask) != SpectateMode::None);
			HandleDelayedPackets();
			HandleDelayedActors();
			ApplyServerTriggers();
		}

		// Once per frame, every relevance test of the frame grows its box by it
		Vector2i worldViewBound = GetWorldViewBound();
		_relevanceScale = Vector2f((float)worldViewBound.X / (float)DefaultWidth, (float)worldViewBound.Y / (float)DefaultHeight);

		LevelHandler::OnBeginFrame();

		if (_isServer) {
			ShowDueAnnouncements();
			if (auto* administration = _networkManager->GetAdministration()) {
				administration->Update();
			}

			// Send pending SFX (a local session never queues any - PlaySfx() doesn't build packets there)
			for (const auto& sfx : _pendingSfx) {
				std::uint32_t actorId;
				{
					std::unique_lock lock(_lock);
					auto it = _remotingActors.find(sfx.Actor);
					if (it == _remotingActors.end()) {
						continue;
					}
					actorId = it->second.ActorID;
				}

				MemoryStream packet(13 + sfx.Identifier.size());
				packet.WriteVariableUint32(actorId);
				// TODO: sourceRelative
				// TODO: looping
				packet.WriteValue<std::uint8_t>((std::uint8_t)sfx.Flags);
				packet.WriteValueAsLE<std::uint16_t>(sfx.Gain);
				packet.WriteValueAsLE<std::uint16_t>(sfx.Pitch);
				packet.WriteVariableUint32((std::uint32_t)sfx.Identifier.size());
				packet.Write(sfx.Identifier.data(), (std::uint32_t)sfx.Identifier.size());

				bool sendToAll = ((sfx.Flags & SfxFlags::Exclusive) == SfxFlags::Exclusive);
				Vector2f sourcePos = sfx.Actor->_pos;
				_networkManager->SendTo([this, sendToAll, sourcePos](const Peer& peer) {
					auto peerDesc = _networkManager->GetPeerDescriptor(peer);
					return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized && (sendToAll || IsRelevantToPeer(*peerDesc, sourcePos)));
				}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlaySfx, packet);
			}
			_pendingSfx.clear();
		} else {
			UpdateTrackedSfx();

			// Compared against the last sent state, not PressedActionsLast - the pause menu stops UpdatePressedActions(),
			// which freezes both at the Menu press edge, so that comparison stays true and would send every frame
			auto& input = _playerInputs[0];
			std::uint64_t pressedActions = (_console->IsVisible() ? 0 : input.PressedActions);
#if defined(WITH_ANGELSCRIPT)
			if (_scripts != nullptr && _scripts->GetFirstTick() >= 0) {
				std::uint32_t pressedKeys = (std::uint32_t)input.PressedActions;
				if (_scriptKeyChanges.empty() || _scriptKeyChanges.back().second != pressedKeys) {
					// The server also learns from the first one when the script started
					std::int32_t tick = (_scriptKeyChanges.empty() ? _scripts->GetFirstTick() : _scripts->GetNextTick());
					if (!_scriptKeyChanges.empty() && _scriptKeyChanges.back().first == tick) {
						// The script didn't see the previous one
						_scriptKeyChanges.pop_back();
					} else if (_scriptKeyChanges.size() >= ScriptInputsCount) {
						_scriptKeyChanges.erase(_scriptKeyChanges.begin());
					}
					_scriptKeyChanges.push_back({ tick, pressedKeys });
				}
			}
#endif
			if (pressedActions != _lastSentPressedActions) {
				_lastSentPressedActions = pressedActions;

				MemoryStream packet(12);
				packet.WriteVariableUint32(_lastSpawnedActorId);
				packet.WriteVariableUint64(pressedActions);
				// Sent only when they change, so a lost one would leave the player firing on the server
				_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::PlayerKeyPress, packet);
				// And as the updates are sent, a connection that drops them drops these too (see CheckConnectionGaps())
				_networkManager->SendTo(AllPeers, NetworkChannel::UnreliableUpdates, (std::uint8_t)ClientPacketType::PlayerKeyPress, packet);
			}
		}
	}

	void MpLevelHandler::OnEndFrame()
	{
		// The server allowed or forbade the larger view (a playlist entry, `/set`, a level script), it eases to the new size
		if (_sceneSize.Y > 0 && !_assignedViewports.empty() && _appliedWorldViewBound != GetWorldViewBound()) {
			CommitViewports();
		}
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		// Another game mode, which the views may be shared in, or not anymore
		if (_sceneSize.Y > 0 && ShouldUseDynamicSplitscreen() != (_dynamicSplitscreen != nullptr)) {
			CommitViewports();
		}
#endif

		// The followed player could have moved after the spectator did, the view would be a frame behind it
		for (auto& viewport : _assignedViewports) {
			auto* player = runtime_cast<MpPlayer>(viewport->GetTargetActor());
			Vector2f followedPos;
			if (_spectateFollowActorId != SpectateFreeCamera && player != nullptr && player->GetPlayerType() == PlayerType::Spectate &&
				IsLocalPlayer(player) && TryGetSpectatablePlayerPos(_spectateFollowActorId, followedPos)) {
				player->MoveSpectator(followedPos);
			}
		}

		if (_spectatorCamera != nullptr) {
#if defined(WITH_ADMIN_PANEL)
			UpdateWantedSpectate();
#endif
			_spectatorCamera->Update(GetLevelTimeMult());
		}

		LevelHandler::OnEndFrame();

		if (_isServer) {
			if (!_pendingScriptPlayerChanges.empty()) {
				FlushScriptPlayerChanges();
			}
			// Before the events in the level can change
			GetScriptPlayerMoves();
#if defined(WITH_ANGELSCRIPT)
			if (_scripts != nullptr) {
				FrameStatistics::ScopedTimer timer("Anti-cheat");
				_scripts->UpdatePlayerSandboxes(GetAntiCheatTimeMs());
			}
#endif
		}

		// The clock of the round, the countdowns and the polls go by the time of the level, which a play-test of the level
		// editor may slow down or stop, and a paused local game stops everything
		float timeMult = (!IsPausable() || _pauseMenu == nullptr ? GetLevelTimeMult() : 0.0f);
		auto& serverConfig = _networkManager->GetServerConfiguration();

		if (_isServer) {
			// Applied after the loop, which goes through the players SetPlayerSpectateMode() replaces
			SmallVector<Peer, 0> idleSpectatePeers;
			bool canIdleSpectate = (serverConfig.IdleSpectateTimeSecs > 0 && _levelState != LevelState::Ending && _levelState != LevelState::Ended);

			// The PlayerKeyPress packets are applied before the update, so a press is seen as hit by just one update
			for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
				if (peerDesc->RemotePeer && !peerDesc->IsAuthenticated) {
					// Anything that connects and never authenticates (a stuck client, a port scanner) would otherwise
					// hold a slot for as long as it keeps the connection open
					if (peerDesc->ConnectedSince.GetSecondsSince() >= AuthTimeoutSecs) {
						LOGI("Peer kicked ({}) [{}]: Not authenticated within {} seconds", _networkManager->AddressToString(peer), peer, AuthTimeoutSecs);
						// Re-armed, so a peer that doesn't react to the kick is not kicked again on every frame
						peerDesc->ConnectedSince = TimeStamp::Now();
						_networkManager->Kick(peer, Reason::AuthFailed);
					}
					continue;
				}

				UpdatePeerCooldowns(*peerDesc, timeMult);

				if (auto* remotePlayerOnServer = runtime_cast<RemotePlayerOnServer>(peerDesc->Player)) {
					remotePlayerOnServer->PressedKeysLast = remotePlayerOnServer->PressedKeys;
					remotePlayerOnServer->PressedKeys = remotePlayerOnServer->ReceivedKeys;

					if (peerDesc->LastUpdated == UINT64_MAX && remotePlayerOnServer->_health > 0) {
						std::uint64_t nowMs = GetAntiCheatTimeMs();
						if (nowMs - peerDesc->AntiCheat.SuspendedMs >= AntiCheatSuspendTimeoutMs) {
							// A respawned player can't be hurt until its client acknowledges it, which a modified one could
							// never do. It's moved once more, in case the client only couldn't do it before.
							LOGD("[MP] Player {} \"{}\" didn't acknowledge a warp or respawn in time", remotePlayerOnServer->_playerIndex, peerDesc->PlayerName);
							remotePlayerOnServer->_canTakeDamage = true;
							SuspendPlayerUpdates(*peerDesc, remotePlayerOnServer->_pos, true);
							SendPlayerMoveInstantly(peer, remotePlayerOnServer, remotePlayerOnServer->_pos, remotePlayerOnServer->_speed);
						}
					}

					if (remotePlayerOnServer->PressedKeys == 0) {
						// Both timeouts count from the last input, spectating doesn't reset it, so the kick still follows
						peerDesc->IdleElapsedFrames += timeMult;
						std::int32_t idleSecs = (std::int32_t)(peerDesc->IdleElapsedFrames * FrameTimer::SecondsPerFrame);
						if (serverConfig.IdleKickTimeSecs > 0 && serverConfig.IdleKickTimeSecs <= idleSecs) {
							peerDesc->IdleElapsedFrames = 0.0f;
							_networkManager->Kick(peer, Reason::Idle);
						} else if (canIdleSpectate && peerDesc->IsSpectating == SpectateMode::None && serverConfig.IdleSpectateTimeSecs <= idleSecs) {
							idleSpectatePeers.push_back(peer);
						}
					} else {
						peerDesc->IdleElapsedFrames = 0.0f;
					}
				} else if (peerDesc->RemotePeer) {
					// It takes a place of somebody else also without a player
					constexpr std::int32_t MaxLoadingSecs = 10 * 60;
					bool isLoading = (peerDesc->LevelState < PeerLevelState::LevelLoaded);
					if (!isLoading) {
						peerDesc->IdleElapsedFrames += timeMult;
					}
					peerDesc->LoadingElapsedFrames = (isLoading && _networkManager->GetUndeliveredBytes(peer) == 0 ? peerDesc->LoadingElapsedFrames + timeMult : 0.0f);
					if ((serverConfig.IdleKickTimeSecs > 0 && peerDesc->IdleElapsedFrames * FrameTimer::SecondsPerFrame >= serverConfig.IdleKickTimeSecs) ||
						peerDesc->LoadingElapsedFrames * FrameTimer::SecondsPerFrame >= MaxLoadingSecs) {
						peerDesc->IdleElapsedFrames = 0.0f;
						peerDesc->LoadingElapsedFrames = 0.0f;
						_networkManager->Kick(peer, Reason::Idle);
					}
				}
			}

			if DEATH_UNLIKELY(!idleSpectatePeers.empty()) {
				for (const Peer& peer : idleSpectatePeers) {
					MoveIdlePlayerToSpectate(peer);
				}
				CheckGameEnds();
			}

			if DEATH_UNLIKELY(_spectateFocusActorId != SpectateFreeCamera) {
				// The focused player disconnected, started spectating or finished the race, so the spectators are let go
				Vector2f focusPos;
				if (!TryGetSpectatablePlayerPos(_spectateFocusActorId, focusPos)) {
					String focusName;
					for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
						if (peerDesc->Player != nullptr && (std::uint32_t)peerDesc->Player->_playerIndex == _spectateFocusActorId) {
							focusName = peerDesc->PlayerName;
							break;
						}
					}
					SetSpectateFocus(SpectateFreeCamera);
					if (!focusName.empty()) {
						SendMessageToAllPlayers(ServerMessage(ServerMessageType::SpectateFocusLost, focusName));
					} else {
						SendMessageToAllPlayers(ServerMessage(ServerMessageType::SpectateFocusEnded));
					}
				}
			}

			if DEATH_UNLIKELY(_activePoll != VoteType::None) {
				_activePollTimeLeft -= timeMult;
				if (_activePollTimeLeft <= 0.0f) {
					EndActivePoll();
				}
			}

			if DEATH_UNLIKELY(_overtimeStarted) {
				_overtimeTimeLeft -= timeMult;
				if (_overtimeTimeLeft <= 0.0f) {
					CheckGameEnds();
				}
			}

			// Timers of the game modes (holding control points, jails, carried flags) run every frame
			if (_gameMode != nullptr && _levelState == LevelState::Running) {
				_gameMode->OnUpdate(*this, timeMult);
			}

			// Periodically broadcast the scoreboard (player stats + ping) so the in-game scoreboard stays current,
			// and the team/flag state so late joiners and clients can place the CTF bases/flags
			_scoreboardSyncTime -= timeMult;
			if (_scoreboardSyncTime <= 0.0f) {
				_scoreboardSyncTime = FrameTimer::FramesPerSecond;
				BuildScoreboard();
				RespawnWaitingPlayers();
				bool isAnybodyOut = std::any_of(_players.begin(), _players.end(), [this](Actors::Player* player) {
					return IsPlayerEliminated(static_cast<MpPlayer*>(player));
				});
				if (IsCompetitiveRoundRunning() && (!serverConfig.AllowJoinDuringRound || isAnybodyOut) && !_players.empty() && GetNonSpectatePlayerCount() == 0) {
					// Everybody still here has to wait for the next round, which nobody is left to finish this one for
					LOGI("Nobody plays the round anymore, ending it");
					EndGame(static_cast<MpPlayer*>(nullptr));
				}
				if (IsTeamGameMode(serverConfig.GameMode)) {
					SyncTeamScores();
				}
				// Also for late joiners, objects and roles are otherwise sent only when they change
				if (!_gameModeObjects.empty()) {
					SyncGameModeObjects();
				}
				if (_gameMode != nullptr && IsCustomGameMode(_gameMode->GetMode())) {
					for (auto* player : _players) {
						BroadcastPlayerModeState(static_cast<MpPlayer*>(player));
					}
				}
			}

			// Bosses are activated and simulated only on the server, so clients can't show the boss health bar on
			// their own - broadcast the health whenever it changes (which is rarely, only when the boss is hit)
			if (!_isLocalSession) {
				std::int32_t bossHealth, bossMaxHealth;
				if (!LevelHandler::GetActiveBossHealth(bossHealth, bossMaxHealth)) {
					bossHealth = 0;
					bossMaxHealth = 0;
				}

				if (bossHealth != _activeBossHealth || bossMaxHealth != _activeBossMaxHealth) {
					_activeBossHealth = bossHealth;
					_activeBossMaxHealth = bossMaxHealth;

					MemoryStream packet(11);
					packet.WriteValue<std::uint8_t>((std::uint8_t)LevelPropertyType::BossHealth);
					packet.WriteVariableInt32(bossHealth);
					packet.WriteVariableInt32(bossMaxHealth);

					_networkManager->SendTo([this](const Peer& peer) {
						auto peerDesc = _networkManager->GetPeerDescriptor(peer);
						return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelLoaded);
					}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
				}
			}
		} else {
			// Keep carried flags glued to their carrier using the carrier's already-interpolated position, so the
			// flag moves in lockstep with the player instead of being interpolated independently (which looked choppy)
			UpdateCtfClient();

			// The server only announces when the overtime starts, the countdown shown in the HUD runs locally
			if DEATH_UNLIKELY(_overtimeStarted) {
				_overtimeTimeLeft -= timeMult;
				if (_overtimeTimeLeft <= 0.0f) {
					_overtimeTimeLeft = 0.0f;
				}
			}
		}

		UpdateGameModeObjectVisuals();

		_updateTimeLeft -= timeMult;
		_recalcPositionInRoundTime -= timeMult;
		_gameTimeLeft -= timeMult;

		if (_updateTimeLeft < 0.0f) {
			_updateTimeLeft = FrameTimer::FramesPerSecond / UpdatesPerSecond;

			switch (_levelState) {
				case LevelState::InitialUpdatePending: {
					LOGI("Level \"{}\" is ready", _levelName);

					if (_isServer) {
						ResolveSpecialTriggers();

						if (!_isLocalSession) {
							MemoryStream packet;
							InitializeValidateAssetsPacket(packet);
							for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
								if (!peerDesc->RemotePeer || !peerDesc->IsAuthenticated) {
									continue;
								}
								// Peers that authenticated while the level was loading, nobody could handle it then
								BeginPeerJoin(peer, *peerDesc);
								_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::ValidateAssets, packet);
							}
						}

						if (serverConfig.GameMode == MpGameMode::Cooperation) {
							// Skip pre-game and countdown in cooperation
							_levelState = LevelState::Running;
						} else {
							_levelState = LevelState::PreGame;
							_gameTimeLeft = serverConfig.PreGameSecs * FrameTimer::FramesPerSecond;
							// The pregame is mandatory in some modes (everybody has to be in when lives are counted)
							bool pregameMandatory = (serverConfig.GameMode == MpGameMode::Jailbreak || serverConfig.GameMode == MpGameMode::LastRabbitStanding ||
								serverConfig.GameMode == MpGameMode::ExtendedLastRabbitStanding || serverConfig.GameMode == MpGameMode::TeamLastRabbitStanding ||
								serverConfig.GameMode == MpGameMode::Pestilence);
							if (pregameMandatory && serverConfig.PreGameSecs == 0 && !_isLocalSession) {
								_gameTimeLeft = 30.0f * FrameTimer::FramesPerSecond;
							}
							// Jails are always open during the pregame (trigger 30 releases the prisoners)
							if (serverConfig.GameMode == MpGameMode::Jailbreak) {
								SetTrigger(30, true);
							}
							ShowAlertToAllPlayers(ServerMessage(ServerMessageType::GameWillBeginShortly));
						}

						if (auto webhook = _networkManager->GetWebhook()) {
							// The win condition of the round. An auto-weighted treasure target isn't resolved until the
							// round starts, so it's left out entirely instead of being reported as zero.
							StringView targetLabel; std::uint32_t targetValue = 0;
							switch (serverConfig.GameMode) {
								case MpGameMode::Battle:
								case MpGameMode::TeamBattle:
									// In elimination this limit counts the lives of each player instead of kills to win
									targetLabel = (serverConfig.Elimination ? "Lives"_s : "Kills"_s);
									targetValue = serverConfig.TotalKills;
									break;
								case MpGameMode::CaptureTheFlag:
									targetLabel = "Captures"_s; targetValue = serverConfig.TotalKills;
									break;
								case MpGameMode::LastRabbitStanding:
								case MpGameMode::ExtendedLastRabbitStanding:
									targetLabel = "Lives"_s; targetValue = serverConfig.PlayerLives;
									break;
								case MpGameMode::TeamLastRabbitStanding:
									targetLabel = "Team lives"_s; targetValue = serverConfig.TeamLives;
									break;
								case MpGameMode::RoastTag:
								case MpGameMode::Pestilence:
								case MpGameMode::Jailbreak:
								case MpGameMode::DeathCaptureTheFlag:
								case MpGameMode::FlagRun:
								case MpGameMode::Domination:
								case MpGameMode::HeadHunters:
									targetLabel = "Score"_s; targetValue = serverConfig.TotalKills;
									break;
								case MpGameMode::Race:
								case MpGameMode::TeamRace:
									targetLabel = "Laps"_s; targetValue = serverConfig.TotalLaps;
									break;
								case MpGameMode::TreasureHunt:
								case MpGameMode::TeamTreasureHunt:
									if (!_autoWeightTreasure) {
										targetLabel = "Treasure"_s; targetValue = serverConfig.TotalTreasureCollected;
									}
									break;
								default: break;
							}

							webhook->OnLevelChanged(GetLevelDisplayName(), serverConfig.GameMode, IsReforged(), serverConfig.Elimination,
								targetLabel, targetValue, serverConfig.PlaylistIndex, (std::int32_t)serverConfig.Playlist.size());
						}
					} else {
						_levelState = LevelState::Running;

						std::uint8_t flags = 0;
						if (PreferencesCache::EnableLedgeClimb) {
							flags |= 0x02;
						}

						MemoryStream packet(6);
						packet.WriteValue<std::uint8_t>(flags);
						packet.WriteVariableUint32(_levelNumber);
						_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::LevelReady, packet);
					}
					break;
				}
				case LevelState::PreGame: {
					if (_isServer && _gameTimeLeft <= 0.0f) {
						// TODO: Check all players are ready
						std::int32_t playerCount = GetNonSpectatePlayerCount();
						if (playerCount >= (std::int32_t)serverConfig.MinPlayerCount) {
							_levelState = LevelState::Countdown3;
							_gameTimeLeft = FrameTimer::FramesPerSecond;
							SetControllableToAllPlayers(false);
							WarpAllPlayersToStart();
							SynchronizeGameMode();
							ResetAllPlayerStats();
							static_cast<UI::Multiplayer::MpHUD*>(_hud.get())->ShowCountdown(3);
							LOGI("Starting round...");
						} else {
							_levelState = LevelState::WaitingForMinPlayers;
							_waitingForPlayerCount = (std::int32_t)serverConfig.MinPlayerCount - playerCount;
						}
						SendLevelStateToAllPlayers();
					}
					break;
				}
				case LevelState::WaitingForMinPlayers: {
					if (_isServer) {
						// An admin can change the minimum too
						std::int32_t waitingForPlayerCount = (std::int32_t)serverConfig.MinPlayerCount - GetNonSpectatePlayerCount();
						if (_waitingForPlayerCount != waitingForPlayerCount) {
							_waitingForPlayerCount = waitingForPlayerCount;
							SendLevelStateToAllPlayers();
						}
						// TODO: Check all players are ready
						if (_waitingForPlayerCount <= 0) {
							_levelState = LevelState::Countdown3;
							_gameTimeLeft = FrameTimer::FramesPerSecond;
							SetControllableToAllPlayers(false);
							WarpAllPlayersToStart();
							SynchronizeGameMode();
							ResetAllPlayerStats();
							static_cast<UI::Multiplayer::MpHUD*>(_hud.get())->ShowCountdown(3);
							SendLevelStateToAllPlayers();
							LOGI("Starting round...");
						}
					}
					break;
				}
				case LevelState::Countdown3: {
					if (_isServer && _gameTimeLeft <= 0.0f) {
						_levelState = LevelState::Countdown2;
						_gameTimeLeft = FrameTimer::FramesPerSecond;
						static_cast<UI::Multiplayer::MpHUD*>(_hud.get())->ShowCountdown(2);
						SendLevelStateToAllPlayers();
						RollbackLevelState(true);
					}
					break;
				}
				case LevelState::Countdown2: {
					if (_isServer && _gameTimeLeft <= 0.0f) {
						_levelState = LevelState::Countdown1;
						_gameTimeLeft = FrameTimer::FramesPerSecond;
						static_cast<UI::Multiplayer::MpHUD*>(_hud.get())->ShowCountdown(1);
						SendLevelStateToAllPlayers();
					}
					break;
				}
				case LevelState::Countdown1: {
					if (_isServer && _gameTimeLeft <= 0.0f) {
						_levelState = LevelState::Running;
						_gameTimeLeft = serverConfig.MaxGameTimeSecs * FrameTimer::FramesPerSecond;
						_recalcPositionInRoundTime = RecalcPositionInRoundInterval;
						// Race times are measured from here, so every player gets the same starting point
						_roundStartedFrames = _elapsedFrames;

						SetControllableToAllPlayers(true);
						static_cast<UI::Multiplayer::MpHUD*>(_hud.get())->ShowCountdown(0);
						SendLevelStateToAllPlayers();

						if (_gameMode != nullptr) {
							_gameMode->OnRoundStarted(*this);
						}

						CalculatePositionInRound(true);

						if (auto webhook = _networkManager->GetWebhook()) {
							webhook->OnRoundStarted(GetLevelDisplayName(), serverConfig.GameMode);
						}

						for (auto* player : _players) {
							auto* mpPlayer = static_cast<MpPlayer*>(player);
							auto peerDesc = mpPlayer->GetPeerDescriptor();
							peerDesc->LapStarted = TimeStamp::Now();
							// The first lap is measured from the start as well, not from when the player spawned
							peerDesc->LapsElapsedFrames = _elapsedFrames;

							// The player is invulnerable for a short time after starting a round
							player->SetInvulnerability(serverConfig.SpawnInvulnerableSecs * FrameTimer::FramesPerSecond, Actors::Player::InvulnerableType::Blinking);

							if (peerDesc->RemotePeer) {
								MemoryStream packet(13);
								packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Laps);
								packet.WriteVariableUint32(mpPlayer->_playerIndex);
								packet.WriteVariableUint32(peerDesc->Laps);
								packet.WriteVariableUint32(serverConfig.TotalLaps);
								_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
							}
						}
					}
					break;
				}
				case LevelState::Running: {
					if (_isServer) {
						if (serverConfig.GameMode == MpGameMode::Race || serverConfig.GameMode == MpGameMode::TeamRace) {
							if (_recalcPositionInRoundTime <= 0.0f) {
								_recalcPositionInRoundTime = RecalcPositionInRoundInterval;
								CalculatePositionInRound();
							}
						}
						if (UsesCtfFlags(serverConfig.GameMode)) {
							UpdateCtf(timeMult);
						}
						if DEATH_UNLIKELY(_scoreCheckPending) {
							_scoreCheckPending = false;
							CheckGameEnds();
							break;
						}
						if (serverConfig.GameMode != MpGameMode::Cooperation && serverConfig.MaxGameTimeSecs > 0 && _gameTimeLeft <= 0.0f) {
							EndGameOnTimeOut();
						}
					}
					break;
				}
				case LevelState::Ending: {
					if (_isServer && _gameTimeLeft <= 0.0f) {
						// Championship: if a player reached the points target, crown the overall winner and restart the
						// whole playlist instead of just advancing to the next entry (TotalPlayerPoints == 0 disables this)
						bool hasChampion = false;
						String championName;
						Peer championPeerRef;
						std::uint32_t championPoints = 0;
						if (serverConfig.TotalPlayerPoints > 0) {
							for (auto& [championPeer, peerDesc] : _networkManager->GetPeers()) {
								if (peerDesc->Points > championPoints) {
									championPoints = peerDesc->Points;
									championName = peerDesc->PlayerName;
									championPeerRef = championPeer;
									hasChampion = true;
								}
							}
							if (championPoints < serverConfig.TotalPlayerPoints) {
								hasChampion = false;
							}
						}

						if (hasChampion) {
							ShowAlertToAllPlayers(ServerMessage(ServerMessageType::ChampionshipWon, championName));
							LOGW("Champion is \"{}\" [{}] ({} points)", championName, championPeerRef, championPoints);

							if (auto webhook = _networkManager->GetWebhook()) {
								// Holding shared_ptr copies keeps the referenced player names alive even if someone disconnects
								SmallVector<std::shared_ptr<PeerDescriptor>, 16> ranked;
								for (auto& [rankedPeer, peerDesc] : _networkManager->GetPeers()) {
									if (peerDesc->Player != nullptr || peerDesc->Points > 0) {
										ranked.push_back(peerDesc);
									}
								}

								nCine::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
									return a->Points > b->Points;
								});

								SmallVector<WebhookClient::LeaderboardEntry, 16> standings;
								for (auto& peerDesc : ranked) {
									standings.push_back({ peerDesc->PlayerName, peerDesc->Points });
								}

								webhook->OnChampionshipEnded(championName, championPoints, { standings.data(), standings.size() });
							}

							ResetPeerPoints();
							if (IsPlaylistUsed() && !IsOnlyRoundInPlaylist()) {
								RestartPlaylist();
							} else {
								RestartRound({});
							}
						} else if (!IsPlaylistUsed() || !SkipInPlaylist()) {
							RestartRound({});
						}
					}
					break;
				}
			}

#if defined(DEATH_DEBUG) && defined(WITH_IMGUI)
			_plotIndex = (_plotIndex + 1) % PlotValueCount;

			_actorsCount[_plotIndex] = _actors.size();
			_actorsMaxCount = std::max(_actorsMaxCount, _actorsCount[_plotIndex]);
			_remoteActorsCount[_plotIndex] = 0;
			_mirroredActorsCount[_plotIndex] = 0;
			for (auto& actor : _remoteActors) {
				if (actor.second == nullptr) {
					continue;
				}

				bool isMirrored = (_isServer
					? ActorShouldBeMirrored(actor.second.get())
					: !runtime_cast<Actors::Multiplayer::RemoteActor>(actor.second));

				if (isMirrored) {
					_mirroredActorsCount[_plotIndex]++;
				} else {
					_remoteActorsCount[_plotIndex]++;
				}
			}
			_remotingActorsCount[_plotIndex] = _remotingActors.size();
#endif

			if (_isServer) {
				if (_networkManager->HasInboundConnections()) {
					FrameStatistics::ScopedTimer timer("Net updates");
					SendActorUpdates(timeMult);
					SynchronizePeers(timeMult);
				} else {
					_peerReplication.clear();
#if defined(DEATH_DEBUG)
					_debugUpdateBytesPerSec = 0.0f;
#endif
				}
			} else {
				if (!_players.empty()) {
					Clock& c = nCine::clock();
					std::uint64_t now = c.Now() * 1000 / c.GetFrequency();
					auto player = _players[0];

					RemotePlayerOnServer::PlayerFlags flags = (RemotePlayerOnServer::PlayerFlags)player->_currentSpecialMove;
					if (player->IsFacingLeft()) {
						flags |= RemotePlayerOnServer::PlayerFlags::IsFacingLeft;
					}
					if (player->_renderer.IsDrawEnabled()) {
						flags |= RemotePlayerOnServer::PlayerFlags::IsVisible;
					}
					if (player->_isActivelyPushing) {
						flags |= RemotePlayerOnServer::PlayerFlags::IsActivelyPushing;
					}
					if (PreferencesCache::EnableContinuousJump) {
						flags |= RemotePlayerOnServer::PlayerFlags::EnableContinuousJump;
					}
					if (player->IsGravityFlipped()) {
						flags |= RemotePlayerOnServer::PlayerFlags::GravityFlipped;
					}
					if (player->_playerType == PlayerType::Spectate) {
						flags |= RemotePlayerOnServer::PlayerFlags::IsSpectating;
					}

					if DEATH_UNLIKELY(_pauseMenu != nullptr) {
						flags |= RemotePlayerOnServer::PlayerFlags::InMenu;
					}
					if DEATH_UNLIKELY(_console->IsVisible()) {
						flags |= RemotePlayerOnServer::PlayerFlags::InConsole;
					}

					MemoryStream packet(64);
					packet.WriteVariableUint32(_lastSpawnedActorId);
					packet.WriteVariableUint64(now);
					packet.WriteValueAsLE<std::int32_t>((std::int32_t)(player->_pos.X * 512.0f));
					packet.WriteValueAsLE<std::int32_t>((std::int32_t)(player->_pos.Y * 512.0f));
					packet.WriteValueAsLE<std::int16_t>((std::int16_t)(player->_speed.X * 512.0f));
					packet.WriteValueAsLE<std::int16_t>((std::int16_t)(player->_speed.Y * 512.0f));
					packet.WriteVariableUint32((std::uint32_t)flags);
					WriteScriptInputs(packet);

#if defined(DEATH_DEBUG) && defined(WITH_IMGUI)
					_updatePacketSize[_plotIndex] = packet.GetSize();
					_compressedUpdatePacketSize[_plotIndex] = _updatePacketSize[_plotIndex];
					_updatePacketMaxSize = std::max(_updatePacketMaxSize, _updatePacketSize[_plotIndex]);
#endif

					_networkManager->SendTo(AllPeers, NetworkChannel::UnreliableUpdates, (std::uint8_t)ClientPacketType::PlayerUpdate, packet);
					SendLocalPlayerState();
				}
			}
		}

#if defined(DEATH_DEBUG) && defined(WITH_IMGUI)
		ShowDebugWindow();

		if (PreferencesCache::PerformanceMetrics == PerformanceMetricsLevel::Detailed && ImGui::GetCurrentContext() != nullptr) {
			ImDrawList* drawList = ImGui::GetBackgroundDrawList();

			/*if (_isServer) {
				for (Actors::Player* player : _players) {
					char actorIdString[32];

					Vector2f pos;
					auto it = _playerStates.find(player->_playerIndex);
					if (it != _playerStates.end()) {
						for (std::size_t i = 0; i < arraySize(it->second.StateBuffer); i++) {
							auto posFrom = WorldPosToScreenSpace(it->second.StateBuffer[i].Pos);
							auto posTo = WorldPosToScreenSpace(it->second.StateBuffer[i].Pos + it->second.StateBuffer[i].Speed);

							drawList->AddLine(posFrom, posTo, ImColor(255, 200, 120, 220), 2.0f);
						}

						std::int32_t prevIdx = it->second.StateBufferPos - 1;
						while (prevIdx < 0) {
							prevIdx += std::int32_t(arraySize(it->second.StateBuffer));
						}

						auto posPrev = WorldPosToScreenSpace(it->second.StateBuffer[prevIdx].Pos);
						auto posLocal = WorldPosToScreenSpace(player->_pos);
						drawList->AddLine(posPrev, posLocal, ImColor(255, 60, 60, 220), 2.0f);

						formatString(actorIdString, "%i [%0.1f] %04x", player->_playerIndex, it->second.DeviationTime, it->second.Flags);
					} else {
						formatString(actorIdString, "%i", player->_playerIndex);
					}

					auto aabbMin = WorldPosToScreenSpace({ player->AABB.L, player->AABB.T });
					aabbMin.x += 4.0f;
					aabbMin.y += 3.0f;
					drawList->AddText(aabbMin, ImColor(255, 255, 255), actorIdString);
				}

				for (const auto& [actor, remotingActorInfo] : _remotingActors) {
					char actorIdString[16];
					formatString(actorIdString, "%u", remotingActorInfo.ActorID);

					auto aabbMin = WorldPosToScreenSpace({ actor->AABB.L, actor->AABB.T });
					aabbMin.x += 4.0f;
					aabbMin.y += 3.0f;
					drawList->AddText(aabbMin, ImColor(255, 255, 255), actorIdString);
				}
			} else {
				for (Actors::Player* player : _players) {
					char actorIdString[16];
					formatString(actorIdString, "%i", player->_playerIndex);

					auto aabbMin = WorldPosToScreenSpace({ player->AABB.L, player->AABB.T });
					aabbMin.x += 4.0f;
					aabbMin.y += 3.0f;
					drawList->AddText(aabbMin, ImColor(255, 255, 255), actorIdString);
				}

				for (const auto& [actorId, actor] : _remoteActors) {
					char actorIdString[16];
					formatString(actorIdString, "%u", actorId);

					auto aabbMin = WorldPosToScreenSpace({ actor->AABBInner.L, actor->AABBInner.T });
					aabbMin.x += 4.0f;
					aabbMin.y += 3.0f;
					drawList->AddText(aabbMin, ImColor(255, 255, 255), actorIdString);
				}
			}*/
		}
#endif

		if (_isServer && _players.empty() && !_networkManager->HasInboundConnections()) {
			// If no players are connected, slow the server down to save resources (the packets of a joining one are handled here)
			Thread::Sleep(500);
		}
	}

	void MpLevelHandler::OnInitializeViewport(std::int32_t width, std::int32_t height)
	{
		LevelHandler::OnInitializeViewport(width, height);

		if (_inGameLobby != nullptr) {
			_inGameLobby->SetParent(GetHudParentNode());
		}
	}

	bool MpLevelHandler::OnConsoleCommand(StringView line)
	{
		// Cheats are validated and applied by the server, so a client must not handle them locally - such a
		// command is forwarded below like any other line and the server echoes the result back
		if (_isServer || !ApplyCheat(line, {})) {
			if (LevelHandler::OnConsoleCommand(line)) {
				return true;
			}
		}

		if (_isServer) {
			if (line.hasPrefix('/')) {
				_console->WriteLine(UI::MessageLevel::Echo, line);
				return ProcessCommand({}, line, AdminRights::All);
			}

			auto peerDesc = _networkManager->GetPeerDescriptor(LocalPeer);
			String prefixedMessage = "\f[c:#907060]"_s + peerDesc->PlayerName + ":\f[/c] "_s + line;
			_console->WriteLine(UI::MessageLevel::Echo, prefixedMessage);

			// Chat message - nobody to relay it to in a local session, the echo above is all there is
			if (!_isLocalSession) {
				MemoryStream packet(17 + prefixedMessage.size());
				packet.WriteVariableUint32(0); // TODO: Player index
				packet.WriteValue<std::uint8_t>((std::uint8_t)UI::MessageLevel::Chat);
				packet.WriteVariableUint32((std::uint32_t)prefixedMessage.size());
				packet.Write(prefixedMessage.data(), (std::uint32_t)prefixedMessage.size());
				packet.WriteVariableUint32((std::uint32_t)(prefixedMessage.size() - line.size()));
				packet.WriteVariableUint32(0); // Client ID

				_networkManager->SendTo([this](const Peer& peer) {
					auto peerDesc = _networkManager->GetPeerDescriptor(peer);
					return (peerDesc && peerDesc->LevelState != PeerLevelState::Unknown);
				}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::ChatMessage, packet);

				if (auto webhook = _networkManager->GetWebhook()) {
					webhook->OnChatMessage(peerDesc->PlayerName, line, true);
				}
#if defined(WITH_ANGELSCRIPT)
				if (_scripts != nullptr) {
					// Later, a script can be just saying it (jjChat())
					InvokeAsync([this, message = NetworkManager::SanitizeText(line)]() {
						_scripts->OnChat(0, message);
					});
				}
#endif
			}
		} else {
			if ((line == "/admin"_s || line.hasPrefix("/admin "_s)) && ProcessLocalAdminCommand(line.exceptPrefix(6).trimmed())) {
				return true;
			}

			// Chat message
			MemoryStream packet(9 + line.size());
			packet.WriteVariableUint32(_lastSpawnedActorId);
			packet.WriteValue<std::uint8_t>(0); // Reserved
			packet.WriteVariableUint32((std::uint32_t)line.size());
			packet.Write(line.data(), (std::uint32_t)line.size());
			_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::ChatMessage, packet);
		}

		return true;
	}

#if defined(NCINE_HAS_TOUCH_CONTROLS)
	void MpLevelHandler::OnTouchEvent(const TouchEvent& event)
	{
		LevelHandler::OnTouchEvent(event);

		if (_inGameLobby != nullptr && _inGameLobby->IsVisible() && _pauseMenu == nullptr && !_console->IsVisible()) {
			_inGameLobby->OnTouchEvent(event);
		}
	}
#endif

	void MpLevelHandler::OnMouseDown(const MouseEvent& event)
	{
		if (_spectatorCamera != nullptr && !_console->IsVisible() && (_inGameLobby == nullptr || !_inGameLobby->IsVisible())) {
			_spectatorCamera->OnMouseDown(event);
		}
	}

	void MpLevelHandler::OnMouseUp(const MouseEvent& event)
	{
		if (_spectatorCamera != nullptr) {
			_spectatorCamera->OnMouseUp(event);
		}
	}

	void MpLevelHandler::OnMouseMove(const MouseState& state)
	{
		if (_spectatorCamera != nullptr) {
			_spectatorCamera->OnMouseMove(state);
		}
	}

	void MpLevelHandler::OnMouseWheel(const ScrollEvent& event)
	{
		if (_spectatorCamera != nullptr && !_console->IsVisible() && (_inGameLobby == nullptr || !_inGameLobby->IsVisible())) {
			_spectatorCamera->OnMouseWheel(event);
		}
	}

	IStateHandler::CursorPolicy MpLevelHandler::GetCursorPolicy() const
	{
		return (_spectatorCamera != nullptr && _spectatorCamera->IsCursorNeeded() ? CursorPolicy::Visible : CursorPolicy::Default);
	}

	void MpLevelHandler::AddActor(std::shared_ptr<Actors::ActorBase> actor)
	{
		LevelHandler::AddActor(actor);

		// A local splitscreen session has no peers to remote the actor to
		if (_suppressRemoting || !_isServer || _isLocalSession) {
			return;
		}

		bool scriptOnly = false;
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			// Every machine fires the bullets of a script itself, see HandleScriptedFire()
			if (_scripts->IsFiringScriptedBullet(actor.get()) || _scripts->IsAddingTeamBase()) {
				return;
			}
			// Can't be made of the event map on the clients, see StartRemoting()
			scriptOnly = (_scripts->IsScriptOnlyObject(actor.get()) || _scripts->IsAddingScriptObject());
			// What a mirrored object makes, the clients make too (see LevelScriptLoader::MarkMirrored())
			if (scriptOnly && _scripts->IsRunningMirroredObject()) {
				return;
			}
		}
#endif
		StartRemoting(actor.get(), scriptOnly);
	}

	void MpLevelHandler::StartRemoting(Actors::ActorBase* actorPtr, bool noMirroring)
	{
		bool isMirrored = (!noMirroring && ActorShouldBeMirrored(actorPtr));

		std::uint32_t actorId;
		{
			std::unique_lock lock(_lock);
			actorId = FindFreeActorId();
			_remotingActors[actorPtr] = { actorId, isMirrored };

			// Store only used IDs on server-side
			_remoteActors[actorId] = nullptr;
		}

		if (isMirrored) {
#if defined(WITH_ANGELSCRIPT)
			if (_scripts != nullptr) {
				_scripts->MarkMirrored(actorPtr);
			}
#endif
			Vector2i originTile = actorPtr->_originTile;
			const auto& eventTile = _eventMap->GetEventTile(originTile.X, originTile.Y);
			if (eventTile.Event != EventType::Empty) {
				MemoryStream packet(24 + Events::EventSpawner::SpawnParamsSize);
				packet.WriteVariableUint32(actorId);
				packet.WriteVariableUint32((std::uint32_t)eventTile.Event);
				packet.Write(eventTile.EventParams, Events::EventSpawner::SpawnParamsSize);
				packet.WriteVariableUint32((std::uint32_t)eventTile.EventFlags);
				packet.WriteVariableInt32((std::int32_t)originTile.X);
				packet.WriteVariableInt32((std::int32_t)originTile.Y);
				packet.WriteVariableInt32((std::int32_t)actorPtr->_renderer.GetLayer());

				_networkManager->SendTo([this](const Peer& peer) {
					auto peerDesc = _networkManager->GetPeerDescriptor(peer);
					return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
				}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::CreateMirroredActor, packet);
			}
		} else {
			MemoryStream packet;
			InitializeCreateRemoteActorPacket(packet, actorId, actorPtr);

			SmallVector<ReplicationPeer, 8> peers;
			CollectReplicationPeers(peers);
			SmallVector<Vector2f, 16> playerPositions;
			CollectPlayerPositions(playerPositions);
			for (const auto& rp : peers) {
				// Created on the peer once it gets close, see SendActorUpdates()
				if (!IsActorRelevantToPeer(rp, actorPtr->_pos, false, playerPositions)) {
					auto& state = _peerReplication[rp.RemotePeer].Actors[actorId];
					state = {};
					state.IsKnown = false;
					state.IsRelevant = false;
					continue;
				}
				_networkManager->SendTo(rp.RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::CreateRemoteActor, packet);
			}
		}
	}

	std::uint32_t MpLevelHandler::GetSfxActorId(Actors::ActorBase* self, StringView identifier, bool& excludeSelf)
	{
		if (auto* player = runtime_cast<Actors::Player>(self)) {
			// The owner plays its own sounds from its own simulation, except for these, which only the server decides
			excludeSelf = (!identifier.hasPrefix("EndOfLevel"_s) && !identifier.hasPrefix("Pickup"_s) && !identifier.hasPrefix("Weapon"_s));
			return player->_playerIndex;
		}

		excludeSelf = false;
		std::unique_lock lock(_lock);
		auto it = _remotingActors.find(self);
		return (it != _remotingActors.end() ? it->second.ActorID : UINT32_MAX);
	}

	std::shared_ptr<AudioBufferPlayer> MpLevelHandler::PlaySfx(Actors::ActorBase* self, StringView identifier, AudioBuffer* buffer, const Vector3f& pos, bool sourceRelative, float gain, float pitch, SfxFlags flags)
	{
		Vector3f adjustedPos = pos;

		// Nothing to broadcast in a local session (and no RemotePlayerOnServer can exist there either), an ambient sound is
		// played by the copy every client has
		if (_isServer && !_isLocalSession && runtime_cast<Actors::Environment::AmbientSound>(self) == nullptr) {
			bool excludeSelf;
			std::uint32_t actorId = GetSfxActorId(self, identifier, excludeSelf);

			if (sourceRelative) {
				// Remote players don't have local viewport, so SFX cannot be relative to them
				if (auto* remotePlayer = runtime_cast<RemotePlayerOnServer>(self)) {
					sourceRelative = false;
					Vector2f pos = remotePlayer->GetPos();
					adjustedPos.X += pos.X;
					adjustedPos.Y += pos.Y;
				}
			}

			if (actorId != UINT32_MAX) {
				MemoryStream packet(13 + identifier.size());
				packet.WriteVariableUint32(actorId);
				// TODO: sourceRelative
				// TODO: looping
				packet.WriteValue<std::uint8_t>((std::uint8_t)flags);
				packet.WriteValueAsLE<std::uint16_t>(floatToHalf(gain));
				packet.WriteValueAsLE<std::uint16_t>(floatToHalf(pitch));
				packet.WriteVariableUint32((std::uint32_t)identifier.size());
				packet.Write(identifier.data(), (std::uint32_t)identifier.size());

				Actors::ActorBase* excludedPlayer = (excludeSelf ? self : nullptr);
				// A sound far from a peer isn't heard, and would tell where its source is. An exclusive one can be
				// long and is moved with its actor, so it's sent to everyone.
				bool sendToAll = ((flags & SfxFlags::Exclusive) == SfxFlags::Exclusive || self == nullptr);
				Vector2f sourcePos = (self != nullptr ? self->_pos : Vector2f::Zero);
				_networkManager->SendTo([this, excludedPlayer, sendToAll, sourcePos](const Peer& peer) {
					auto peerDesc = _networkManager->GetPeerDescriptor(peer);
					return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized && (excludedPlayer == nullptr || excludedPlayer != peerDesc->Player) &&
						(sendToAll || IsRelevantToPeer(*peerDesc, sourcePos)));
				}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlaySfx, packet);
			} else {
				// Actor is probably not fully created yet, try it later again
				_pendingSfx.emplace_back(self, identifier, floatToHalf(gain), floatToHalf(pitch), flags);
			}
		}

		return LevelHandler::PlaySfx(self, identifier, buffer, adjustedPos, sourceRelative, gain, pitch, flags);
	}

	void MpLevelHandler::StopSfx(Actors::ActorBase* self, StringView identifier, AudioBufferPlayer* player)
	{
		if (_isServer && !_isLocalSession) {
			bool excludeSelf;
			std::uint32_t actorId = GetSfxActorId(self, identifier, excludeSelf);

			if (actorId != UINT32_MAX) {
				MemoryStream packet(8 + identifier.size());
				packet.WriteVariableUint32(actorId);
				packet.WriteVariableUint32((std::uint32_t)identifier.size());
				packet.Write(identifier.data(), (std::uint32_t)identifier.size());

				// Sent to exactly the peers the sound itself went to
				Actors::ActorBase* excludedPlayer = (excludeSelf ? self : nullptr);
				_networkManager->SendTo([this, excludedPlayer](const Peer& peer) {
					auto peerDesc = _networkManager->GetPeerDescriptor(peer);
					return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized && (excludedPlayer == nullptr || excludedPlayer != peerDesc->Player));
				}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::StopSfx, packet);
			} else {
				// Not sent yet either, so the stop is just the sound never going out
				for (std::int32_t i = (std::int32_t)_pendingSfx.size() - 1; i >= 0; i--) {
					if (_pendingSfx[i].Actor == self && _pendingSfx[i].Identifier == identifier) {
						_pendingSfx.erase(i);
					}
				}
			}
		}

		LevelHandler::StopSfx(self, identifier, player);
	}

	std::shared_ptr<AudioBufferPlayer> MpLevelHandler::PlayCommonSfx(StringView identifier, const Vector3f& pos, float gain, float pitch)
	{
		if (_isServer && !_isLocalSession) {
			MemoryStream packet(16 + identifier.size());
			packet.WriteVariableInt32((std::int32_t)pos.X);
			packet.WriteVariableInt32((std::int32_t)pos.Y);
			// TODO: looping
			packet.WriteValueAsLE<std::uint16_t>(floatToHalf(gain));
			packet.WriteValueAsLE<std::uint16_t>(floatToHalf(pitch));
			packet.WriteVariableUint32((std::uint32_t)identifier.size());
			packet.Write(identifier.data(), (std::uint32_t)identifier.size());

			Vector2f sourcePos = Vector2f(pos.X, pos.Y);
			_networkManager->SendTo([this, sourcePos](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized && IsRelevantToPeer(*peerDesc, sourcePos));
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayCommonSfx, packet);
		}

		return LevelHandler::PlayCommonSfx(identifier, pos, gain, pitch);
	}

	void MpLevelHandler::WarpCameraToTarget(Actors::ActorBase* actor, bool fast)
	{
		LevelHandler::WarpCameraToTarget(actor, fast);
	}

	void MpLevelHandler::BroadcastTriggeredEvent(Actors::ActorBase* initiator, EventType eventType, std::uint8_t* eventParams)
	{
		float prevWaterLevel = _waterLevel, prevWaterLevelTarget = _waterLevelTarget;
		LevelHandler::BroadcastTriggeredEvent(initiator, eventType, eventParams);

		// The waves move the level too, by a few pixels
		constexpr float MaxWaveHeight = 16.0f;
		if (_isServer && !_isLocalSession && eventType == EventType::ModifierSetWater &&
			(_waterLevelTarget != prevWaterLevelTarget || std::abs(_waterLevel - prevWaterLevel) > MaxWaveHeight)) {
			// Only the client that touched it knows of it
			MemoryStream packet;
			InitializeWaterLevelPacket(packet);
			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelLoaded);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
		}
	}

	void MpLevelHandler::BeginLevelChange(Actors::ActorBase* initiator, ExitType exitType, StringView nextLevel)
	{
		if (!_isServer || _nextLevelType != ExitType::None || _levelState != LevelState::Running) {
			// Level can be changed only by server
			return;
		}

		if DEATH_UNLIKELY(_gameMode == nullptr) {
			// No active game mode (MpGameMode::Unknown) - nothing to change
			return;
		}

		// The active game mode decides what reaching the level exit means; the host carries out that decision.
		auto* mpPlayer = runtime_cast<MpPlayer>(initiator);	// nullptr for a defeated boss or a level script
		switch (_gameMode->OnLevelExitReached(*this, mpPlayer)) {
			case LevelExitAction::Ignore:
				// Competitive modes with no level-exit win condition (Battle / TeamBattle / Capture The Flag)
				return;
			case LevelExitAction::WarpToStartIncrementLap: {
				// Race / TeamRace: warp the finisher back to the start line and count a lap (unless already warping)
				if (mpPlayer == nullptr) {
					return;
				}
				if (mpPlayer->_currentTransition == nullptr ||
					(mpPlayer->_currentTransition->State != AnimState::TransitionWarpIn && mpPlayer->_currentTransition->State != AnimState::TransitionWarpOut &&
						mpPlayer->_currentTransition->State != AnimState::TransitionWarpInFreefall && mpPlayer->_currentTransition->State != AnimState::TransitionWarpOutFreefall)) {
					Vector2f spawnPosition = GetSpawnPoint(mpPlayer->_playerTypeOriginal, mpPlayer->GetPeerDescriptor()->Team);
					mpPlayer->WarpToPosition(spawnPosition, WarpFlags::IncrementLaps);
				}
				return;
			}
			case LevelExitAction::EndGameForInitiator:
				// Treasure Hunt / Team Treasure Hunt: the escaping player (with enough treasure) wins the round
				CalculatePositionInRound();
				if (IsTeamGameMode(GetGameMode())) {
					EndGameWithTeam(mpPlayer->GetPeerDescriptor()->Team);
				} else {
					EndGame(mpPlayer);
				}
				return;
			case LevelExitAction::ChangeToNextLevel:
				break;	// Cooperation: proceed to the shared level-change code below
		}

		if (nextLevel.empty()) {
			nextLevel = ((exitType & ExitType::TypeMask) == ExitType::Bonus && !_defaultSecretLevel.empty() ? _defaultSecretLevel : _defaultNextLevel);
		}

		LOGD("Changing level to \"{}\" (0x{:.2x})", nextLevel, exitType);

		// A level that says nothing about the next one ends the same as the last one of an episode
		if (nextLevel.empty() || nextLevel == ":end"_s || nextLevel == ":credits"_s) {
			String continuedLevel;
			if (IsPlaylistUsed() && SelectNextInPlaylist()) {
				// Don't switch immediately - play the warp-out transition first (like a normal level change) and
				// apply the playlist entry once it finishes (see HandleLevelChange)
				_enqueuedPlaylistChange = true;
			} else if (!_isLocalSession && (nextLevel.empty() || ContentResolver::Get().IsHeadless())) {
				continuedLevel = GetLevelAfterEpisode(nextLevel);
				nextLevel = continuedLevel;
			}
			StartLevelChange(initiator, exitType, nextLevel);
		} else {
			StartLevelChange(initiator, exitType, nextLevel);
		}
	}

	void MpLevelHandler::HandleScriptLevelChange(ExitType exitType, StringView nextLevel)
	{
		if (!_isServer || _gameMode == nullptr || GetGameMode() == MpGameMode::Cooperation) {
			BeginLevelChange(nullptr, exitType, nextLevel);
			return;
		}
		if (_nextLevelType != ExitType::None || _levelState == LevelState::Ending) {
			return;
		}

		// A level exit doesn't end a round of the other modes, but the script of the server can end any of them. If it doesn't say
		// what follows, it's the next round of the playlist.
		if (nextLevel.empty()) {
			if (IsPlaylistUsed()) {
				_enqueuedPlaylistChange = (!IsOnlyRoundInPlaylist() && SelectNextInPlaylist());
			} else if (_defaultNextLevel != ":end"_s && _defaultNextLevel != ":credits"_s) {
				nextLevel = _defaultNextLevel;
			}
			if (nextLevel.empty()) {
				nextLevel = _levelName;
			}
		}
		LOGI("Script changes level to \"{}\" (0x{:.2x})", nextLevel, exitType);
		StartLevelChange(nullptr, exitType, nextLevel);
	}

	void MpLevelHandler::StartLevelChange(Actors::ActorBase* initiator, ExitType exitType, StringView nextLevel)
	{
		LevelHandler::BeginLevelChange(initiator, exitType, nextLevel);

		if (!_isLocalSession && (exitType & ExitType::FastTransition) != ExitType::FastTransition) {
			float fadeOutDelay = _nextLevelTime - 40.0f;

			MemoryStream packet(4);
			packet.WriteVariableInt32((std::int32_t)fadeOutDelay);

			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelLoaded);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::FadeOut, packet);
		}
	}

	void MpLevelHandler::SendPacket(const Actors::ActorBase* self, ArrayView<const std::uint8_t> data)
	{
		// Without peers there's nobody to send it to, and a server doesn't take commands for actors from clients
		if DEATH_UNLIKELY(_isLocalSession || !_isServer) {
			return;
		}

		std::uint32_t targetActorId = 0;
		{
			std::unique_lock lock(_lock);
			auto it = _remotingActors.find(const_cast<Actors::ActorBase*>(self));
			if (it != _remotingActors.end()) {
				targetActorId = it->second.ActorID;
			}
		}
		if DEATH_UNLIKELY(targetActorId == 0) {
			LOGW("Remote actor not found");
			return;
		}

		MemoryStream packet(4 + data.size());
		packet.WriteVariableUint32(targetActorId);
		packet.Write(data.data(), data.size());

		_networkManager->SendTo([this](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelLoaded);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::Rpc, packet);
	}

	void MpLevelHandler::HandleBossActivated(Actors::Bosses::BossBase* boss, Actors::ActorBase* initiator)
	{
		constexpr float MinDistance = 128.0f;

		if (initiator == nullptr || GetGameMode() != MpGameMode::Cooperation) {
			// Only cooperation fights it together
			return;
		}

		Vector2f pos = initiator->_pos;
		for (auto* player : _players) {
			if (player == initiator) {
				// The initiator already handled the event itself in Player::OnHandleCollision
				continue;
			}

			// Same as the single-player AreaActivateBoss handling: let sugar rush run out almost immediately instead of
			// carrying it into the boss fight. The event is processed server-side only, so the other players never see
			// it themselves; PlayerOnServer::OnUpdate then pushes the end to the peers.
			if (player->_sugarRushLeft > 1.0f) {
				player->_sugarRushLeft = 1.0f;
			}

			// Dead players and spectators are left alone. Warping a player whose death animation is still playing
			// replaced it with the warp and ran its callback early, and with the boss now active that callback delays
			// the respawn - disabling gravity and all collisions. The warp-out then gave the player gravity and control
			// back but not the collisions, so they fell straight through the tile map. The respawn is resolved normally
			// instead: while the boss fight goes on, the player waits for it.
			if (player->_health <= 0 || player->_playerType == PlayerType::Spectate) {
				continue;
			}

			if ((player->_pos - pos).Length() >= MinDistance) {
				player->WarpToPosition(pos, WarpFlags::Default);
			}
		}
	}

	void MpLevelHandler::HandleLevelChange(LevelInitialization&& levelInit)
	{
		// End-of-episode playlist change was deferred until the warp-out transition finished (see BeginLevelChange).
		// ApplyFromPlaylist() builds its own initialization and re-enters this method with the flag cleared.
		if (_enqueuedPlaylistChange) {
			_enqueuedPlaylistChange = false;
			if (ApplyFromPlaylist()) {
				return;
			}
		}

		if (_isServer && !KeepsProgression()) {
			// Weapons and the score of a competitive round don't belong to somebody who left during it and comes back in the next one
			_networkManager->ClearDisconnectedPeerStates();
		}
		if (_isServer && _autoWeightTreasure) {
			// The target was counted from the gems of this level
			_networkManager->GetServerConfiguration().TotalTreasureCollected = 0;
		}
		if (_isServer && _networkManager->ApplyNextRoundOptions()) {
			// The configuration was changed during the round
			levelInit.IsReforged = _networkManager->GetServerConfiguration().ReforgedGameplay;
		}

		if (_isLocalSession) {
			// Still in the same session, but the progress of cooperation is saved
			levelInit.LocalMultiplayerGameMode = (std::uint8_t)_networkManager->GetServerConfiguration().GameMode;
		}
		levelInit.IsLocalSession = false;
		LevelHandler::HandleLevelChange(Death::move(levelInit));
	}

	void MpLevelHandler::HandleGameOver(Actors::Player* player)
	{
		// In a local cooperation session the lives system is active (exactly like classic splitscreen co-op): when a
		// player runs out of lives the whole session ends and returns to the game-over screen. Competitive modes use
		// infinite respawns, and online sessions never reach this path at all - Player::OnPerishInner only calls
		// HandleGameOver in local sessions once lives are exhausted - so this is gated to local cooperation.
		if (IsLocalSession() && _networkManager->GetServerConfiguration().GameMode == MpGameMode::Cooperation) {
			LevelHandler::HandleGameOver(player);
		}
	}

	bool MpLevelHandler::HandlePlayerDied(Actors::Player* player)
	{
		// A boss of a script is fought as one of the game, before the death ends the fight for the player
		bool inScriptBossFight = false;
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			inScriptBossFight = (_activeBoss == nullptr && _scripts->IsInBossFight(player));
			Actors::ActorBase* killer = (_isServer ? GetWeaponOwner(static_cast<PlayerOnServer*>(player)->_lastAttacker.get()) : nullptr);
			_scripts->OnPlayerDied(player, killer);
		}
#endif

		// TODO
		//return LevelHandler::HandlePlayerDied(player, collider);

		if (_isServer) {
			auto* mpPlayer = static_cast<PlayerOnServer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			// The game mode decides where the player respawns (its own checkpoint vs. a fresh spawn point, or a jail), the
			// spawn invulnerability, and while the round is running also whether the player may respawn at all
			RespawnDecision respawn = { true, true, Vector2f::Zero, 0.0f };
			if (_gameMode != nullptr) {
				respawn = _gameMode->DecideRespawn(*this, mpPlayer);
			}
			bool isEliminated = (_levelState == LevelState::Running && IsPlayerEliminated(mpPlayer));

			bool canRespawn = (_enableSpawning && _nextLevelType == ExitType::None &&
				(_levelState != LevelState::Running || (!isEliminated && respawn.CanRespawn)));
			bool shouldRollback = false;

			bool isBossFight = (IsBossFightActive() || (inScriptBossFight && GetGameMode() == MpGameMode::Cooperation));
			if (canRespawn && isBossFight) {
				bool anyoneAlive = false;
				for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
					if (peerDesc->Player && peerDesc->Player->_health > 0) {
						anyoneAlive = true;
						break;
					}
				}

				if (anyoneAlive) {
					// If at least one player is alive, don't rollback yet
					canRespawn = false;
				} else {
					if (_activeBoss != nullptr && _activeBoss->OnPlayerDied()) {
						_activeBoss = nullptr;
					}

					shouldRollback = true;
				}
			}

			if (canRespawn) {
				LimitCameraView(mpPlayer, mpPlayer->_pos, 0, 0);

				// The caller moves the player to the checkpoint right away, straight from where it died and while it's
				// still visible, so the peers have to be told it's a teleport - they would slide it across the level
				mpPlayer->_justWarped = true;

				if (shouldRollback) {
					LOGI("Rolling back to checkpoint");
					for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
						if (peerDesc->Player && peerDesc->Player != player) {
							peerDesc->Player->Respawn(mpPlayer->_checkpointPos);

							if (peerDesc->RemotePeer) {
								SendPlayerRespawn(*peerDesc, mpPlayer->_checkpointPos, true);
							}
						}
					}

					RollbackLevelState(false);
				}

				if (_gameMode != nullptr) {
					// Cooperation keeps the checkpoint, competitive modes move to a spawn point
					if (!respawn.UseCheckpoint) {
						mpPlayer->_checkpointPos = respawn.SpawnPos;
					}
					if (respawn.InvulnerableSecs > 0.0f) {
						mpPlayer->SetInvulnerability(respawn.InvulnerableSecs * FrameTimer::FramesPerSecond, Actors::Player::InvulnerableType::Blinking);
					}
					peerDesc->SpawnedFrames = _elapsedFrames;
					_gameMode->OnPlayerSpawned(*this, mpPlayer);
				}
			}

			if (_levelState != LevelState::Running) {
				if (canRespawn && peerDesc->RemotePeer) {
					SendPlayerRespawn(*peerDesc, mpPlayer->_checkpointPos, shouldRollback);
				}
				return canRespawn;
			}

			if (isEliminated) {
				if (peerDesc->DeathElapsedFrames == FLT_MAX) {
					peerDesc->DeathElapsedFrames = _elapsedFrames;
				}
				// The player is out until the next round, so it can at least watch the others
				SetPlayerOut(mpPlayer, true);
			}

			if (canRespawn && peerDesc->RemotePeer) {
				SendPlayerRespawn(*peerDesc, mpPlayer->_checkpointPos, shouldRollback);
			}

			CheckGameEnds();

			return canRespawn;
		} else {
			auto* mpPlayer = static_cast<RemotablePlayer*>(player);
			if (mpPlayer->RespawnPending) {
				mpPlayer->RespawnPending = false;
				player->_checkpointPos = mpPlayer->RespawnPos;
#if defined(WITH_ANGELSCRIPT)
				if (_scripts != nullptr && mpPlayer->RespawnReloadsLevel) {
					_scripts->OnLocalLevelReload();
				}
#endif
				SendPlayerAckWarped(player->_checkpointPos, player->_speed);
				return true;
			}

			return false;
		}
	}

	void MpLevelHandler::HandlePlayerWarped(Actors::Player* player, Vector2f prevPos, WarpFlags flags)
	{
		LevelHandler::HandlePlayerWarped(player, prevPos, flags);

		if (_isServer) {
			auto* mpPlayer = static_cast<PlayerOnServer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			mpPlayer->_justWarped = true;

			if ((flags & WarpFlags::IncrementLaps) == WarpFlags::IncrementLaps && _levelState == LevelState::Running) {
				// Don't allow laps to be quickly incremented twice in a row. A last lap *later* than now can only be a
				// timestamp left over from an earlier level (the time starts over with every level, the descriptor
				// doesn't), which refused every lap of that player until the clock caught up with it.
				float sinceLastLap = (_elapsedFrames - peerDesc->LapsElapsedFrames);
				if (sinceLastLap < 0.0f || sinceLastLap > 2.0f * FrameTimer::FramesPerSecond) {
					peerDesc->Laps++;
					auto now = TimeStamp::Now();
					float lapSecs = (now - peerDesc->LapStarted).GetSeconds();
					//peerDesc->LapsElapsedFrames += (now - peerDesc->LapStarted).seconds() * FrameTimer::FramesPerSecond;
					peerDesc->LapsElapsedFrames = _elapsedFrames;
					peerDesc->LapStarted = now;
					// The player is warped back to the start line, so their progress along the track starts over
					peerDesc->RaceProgress = 0.0f;

					LOGI("Player {} \"{}\" finished lap ({})", mpPlayer->_playerIndex, peerDesc->PlayerName, peerDesc->Laps);

					if (auto webhook = _networkManager->GetWebhook()) {
						auto& serverConfig = _networkManager->GetServerConfiguration();
						webhook->OnPlayerLapFinished(peerDesc->PlayerName, lapSecs, peerDesc->Laps, serverConfig.TotalLaps);
					}

					CheckGameEnds();
				} else {
					LOGW("Player {} \"{}\" attempted to increment laps twice in a row", mpPlayer->_playerIndex, peerDesc->PlayerName);
				}
			}

			if (peerDesc->RemotePeer) {
				// The owning client keeps reporting its pre-warp position for a round trip, so suppress its position
				// updates (and thus the anti-cheat teleport check) until it acknowledges this warp. This is the same
				// grace (LastUpdated parked at UINT64_MAX) the respawn paths use; without it every warp/round-start/
				// boss-gather flags a false teleport because the flag that used to guard it was consumed a frame later.
				SuspendPlayerUpdates(*peerDesc, mpPlayer->_pos);

				if ((flags & WarpFlags::IncrementLaps) == WarpFlags::IncrementLaps && _levelState == LevelState::Running) {
					auto& serverConfig = _networkManager->GetServerConfiguration();

					MemoryStream packet2(13);
					packet2.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Laps);
					packet2.WriteVariableUint32(mpPlayer->_playerIndex);
					packet2.WriteVariableUint32(peerDesc->Laps);
					packet2.WriteVariableUint32(serverConfig.TotalLaps);
					_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet2);
				}

				MemoryStream packet(20);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValueAsLE<std::int32_t>((std::int32_t)(mpPlayer->_pos.X * 512.0f));
				packet.WriteValueAsLE<std::int32_t>((std::int32_t)(mpPlayer->_pos.Y * 512.0f));
				packet.WriteValueAsLE<std::int16_t>((std::int16_t)(mpPlayer->_speed.X * 512.0f));
				packet.WriteValueAsLE<std::int16_t>((std::int16_t)(mpPlayer->_speed.Y * 512.0f));
				packet.WriteValueAsLE<std::int16_t>((std::int16_t)(mpPlayer->_externalForce.X * 512.0f));
				packet.WriteValueAsLE<std::int16_t>((std::int16_t)(mpPlayer->_externalForce.Y * 512.0f));
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerMoveInstantly, packet);
			}
		} else {
			SendPlayerAckWarped(player->_pos, player->_speed);
		}
	}

	void MpLevelHandler::SendPlayerAckWarped(Vector2f pos, Vector2f speed)
	{
		Clock& c = nCine::clock();
		std::uint64_t now = c.Now() * 1000 / c.GetFrequency();

		MemoryStream packetAck(24);
		packetAck.WriteVariableUint32(_lastSpawnedActorId);
		packetAck.WriteVariableUint64(now);
		packetAck.WriteValueAsLE<std::int32_t>((std::int32_t)(pos.X * 512.0f));
		packetAck.WriteValueAsLE<std::int32_t>((std::int32_t)(pos.Y * 512.0f));
		packetAck.WriteValueAsLE<std::int16_t>((std::int16_t)(speed.X * 512.0f));
		packetAck.WriteValueAsLE<std::int16_t>((std::int16_t)(speed.Y * 512.0f));
		_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::PlayerAckWarped, packetAck);
	}

	void MpLevelHandler::HandlePlayerPushed(Actors::Player* player, float controlLossTime)
	{
		// A server-side force was applied to the player (boss attack, explosion, bumper, ...). Resync the
		// resulting position/velocity to the owning client so it isn't overwritten by the client's own state.
		HandlePlayerBumped(player, controlLossTime);
	}

	void MpLevelHandler::HandlePlayerCoins(Actors::Player* player, std::int32_t prevCount, std::int32_t newCount)
	{
		//LevelHandler::HandlePlayerCoins(player, prevCount, newCount);

		if (_isServer) {
			// Coins are shared in cooperation, add it also to all other local players
			auto& serverConfig = _networkManager->GetServerConfiguration();
			if (serverConfig.GameMode == MpGameMode::Cooperation) {
				// Coins are shared in cooperation - the mode adds the increment onto every other local player
				if (_gameMode != nullptr) {
					_gameMode->OnCoinsCollected(*this, player, prevCount, newCount);
				}

				for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
					if (peerDesc->RemotePeer && peerDesc->Player) {
						MemoryStream packet(9);
						packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Coins);
						packet.WriteVariableUint32(peerDesc->Player->_playerIndex);
						packet.WriteVariableInt32(peerDesc->Player->_inventory.Coins);
						_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
					}
				}

				_hud->ShowCoins(newCount);
			} else {
				auto* mpPlayer = static_cast<MpPlayer*>(player);
				auto peerDesc = mpPlayer->GetPeerDescriptor();

				if (peerDesc->RemotePeer) {
					MemoryStream packet(9);
					packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Coins);
					packet.WriteVariableUint32(mpPlayer->_playerIndex);
					packet.WriteVariableInt32(newCount);
					_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
				}

				// Show notification only for local players (which have assigned viewport)
				for (auto& viewport : _assignedViewports) {
					if (viewport->_targetActor == player) {
						_hud->ShowCoins(newCount);
						break;
					}
				}
			}
		}
	}

	void MpLevelHandler::HandlePlayerGems(Actors::Player* player, std::uint8_t gemType, std::int32_t prevCount, std::int32_t newCount)
	{
		if (_isServer) {
			auto& serverConfig = _networkManager->GetServerConfiguration();
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (serverConfig.GameMode == MpGameMode::TreasureHunt || serverConfig.GameMode == MpGameMode::TeamTreasureHunt) {
				// Count gems as treasure
				if (newCount > prevCount && _levelState == LevelState::Running) {
					std::int32_t weightedCount = GetTreasureWeight(gemType);
					peerDesc->TreasureCollected += (newCount - prevCount) * weightedCount;

					if (peerDesc->RemotePeer) {
						MemoryStream packet(9);
						packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::TreasureCollected);
						packet.WriteVariableUint32(mpPlayer->_playerIndex);
						packet.WriteVariableUint32(peerDesc->TreasureCollected);
						_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
					}

					CheckGameEnds();
				}
			} else {
				// Show standard gems notification
				if (peerDesc->RemotePeer) {
					MemoryStream packet(10);
					packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Gems);
					packet.WriteVariableUint32(mpPlayer->_playerIndex);
					packet.WriteValue<std::uint8_t>(gemType);
					packet.WriteVariableInt32(newCount);
					_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);

					MemoryStream packet2(9);
					packet2.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::TreasureCollected);
					packet2.WriteVariableUint32(mpPlayer->_playerIndex);
					packet2.WriteVariableUint32(peerDesc->TreasureCollected);
					_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet2);
				}

				// Show notification only for local players (which have assigned viewport)
				for (auto& viewport : _assignedViewports) {
					if (viewport->_targetActor == player) {
						_hud->ShowGems(gemType, newCount);
						break;
					}
				}
			}

			if (_gameMode != nullptr && _levelState == LevelState::Running) {
				_gameMode->OnGemsCollected(*this, player, gemType, prevCount, newCount);
			}
		}
	}

	void MpLevelHandler::SetCheckpoint(Actors::Player* player, Vector2f pos)
	{
		float prevCheckpointFrames = _checkpointFrames;
		LevelHandler::SetCheckpoint(player, pos);
		if (!_isLocalSession) {
			if (GetGameMode() == MpGameMode::Cooperation) {
				// Everybody goes back there after a lost fight with a boss, the level too (see RollbackLevelState())
				_eventMap->CreateCheckpointForRollback();
				_tileMap->CreateCheckpointForRollback();
#if defined(WITH_ANGELSCRIPT)
				if (_scripts != nullptr) {
					_scripts->OnCheckpointCreated();
				}
#endif
			} else {
				// A round starts with the level as it was loaded
				_checkpointFrames = prevCheckpointFrames;
			}
		}

		// The light the checkpoint was activated in, taken from the activating player rather than from its viewport so
		// it's also correct on a dedicated server (and for a remote player, which has no viewport at all)
		float ambientLight = (player != nullptr ? player->GetCurrentAmbientLight() : _defaultAmbientLight.W);

		_lastCheckpointPos = Vector2f(pos.X, pos.Y - 20.0f);
		_lastCheckpointLight = ambientLight;

		// Checkpoints are activated server-side, so tell every client which light to restore when it respawns there.
		// The base already did this for the server-side players (LevelHandler::SetCheckpoint sets it on all of them).
		for (auto* otherPlayer : _players) {
			HandlePlayerSetAmbientLight(otherPlayer, ambientLight, /*applyNow:*/ false, /*asCheckpoint:*/ true);
		}
	}

	void MpLevelHandler::RollbackToCheckpoint(Actors::Player* player)
	{
		// TODO: Remove this override
		LevelHandler::RollbackToCheckpoint(player);
	}

	void MpLevelHandler::HandleActivateSugarRush(Actors::Player* player)
	{
		// The sugar rush jingle replaces the local music, so it must only play for a player that is actually being
		// played on this machine. On a server every remote player is simulated too, and without this check any
		// player's sugar rush would hijack the host's (or the dedicated server's) music. The owning client plays it
		// itself when it applies PlayerPropertyType::SugarRush.
		if (runtime_cast<RemotePlayerOnServer>(player) != nullptr) {
			return;
		}

		LevelHandler::HandleActivateSugarRush(player);
	}

	void MpLevelHandler::HandleCreateParticleDebrisOnPerish(const Actors::ActorBase* self, Actors::ParticleDebrisEffect effect, Vector2f speed)
	{
		LevelHandler::HandleCreateParticleDebrisOnPerish(self, effect, speed);

		if (_isServer && !_isLocalSession) {
			std::uint32_t targetActorId = 0;
			{
				std::unique_lock lock(_lock);
				auto it = _remotingActors.find(const_cast<Actors::ActorBase*>(self));
				if (it != _remotingActors.end()) {
					targetActorId = it->second.ActorID;
				}
			}
			if (targetActorId != 0) {
				MemoryStream packet(13);
				packet.WriteValue<std::uint8_t>((std::uint8_t)effect);
				packet.WriteVariableUint32(targetActorId);
				packet.WriteVariableInt32((std::int32_t)(speed.X * 100.0f));
				packet.WriteVariableInt32((std::int32_t)(speed.Y * 100.0f));

				Vector2f sourcePos = self->_pos;
				_networkManager->SendTo([this, sourcePos](const Peer& peer) {
					auto peerDesc = _networkManager->GetPeerDescriptor(peer);
					return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized && IsRelevantToPeer(*peerDesc, sourcePos));
				}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::CreateDebris, packet);
			} else {
				LOGW("Remote actor not found");
			}
		}
	}

	void MpLevelHandler::HandleCreateSpriteDebris(const Actors::ActorBase* self, AnimState state, std::int32_t count, float elasticity, bool vanishAtRest)
	{
		LevelHandler::HandleCreateSpriteDebris(self, state, count, elasticity, vanishAtRest);

		if (_isServer && !_isLocalSession) {
			std::uint32_t targetActorId = 0;
			{
				std::unique_lock lock(_lock);
				auto it = _remotingActors.find(const_cast<Actors::ActorBase*>(self));
				if (it != _remotingActors.end()) {
					targetActorId = it->second.ActorID;
				}
			}
			if (targetActorId != 0) {
				MemoryStream packet(18);
				packet.WriteValue<std::uint8_t>(UINT8_MAX); // Effect
				packet.WriteVariableUint32(targetActorId);
				packet.WriteVariableUint32((std::uint32_t)state);
				packet.WriteVariableInt32(count);
				// Last, so a peer that doesn't read it stops before it, see HandleServerPacketCreateDebris()
				packet.WriteValueAsLE<float>(elasticity);
				packet.WriteValue<std::uint8_t>(vanishAtRest ? 1 : 0);

				Vector2f sourcePos = self->_pos;
				_networkManager->SendTo([this, sourcePos](const Peer& peer) {
					auto peerDesc = _networkManager->GetPeerDescriptor(peer);
					return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized && IsRelevantToPeer(*peerDesc, sourcePos));
				}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::CreateDebris, packet);
			} else {
				LOGW("Remote actor not found");
			}
		}
	}

	void MpLevelHandler::HandleCreateEffect(const Effects::EffectEvent& e)
	{
		LevelHandler::HandleCreateEffect(e);

		if (!_isServer || _isLocalSession) {
			return;
		}

		// A flash stays on the weapon of its player, so it's sent relative to the player. The player who fired gets it
		// with PlayerEmitWeaponFlare instead.
		std::uint32_t anchorActorId = 0;
		Peer excludedPeer;
		Vector2f pos = e.Pos;
		if (e.Anchor != nullptr) {
			bool anchorFound = false;
			if (auto* anchorPlayer = runtime_cast<Actors::Player>(e.Anchor)) {
				// The players aren't remoted as the other actors, the clients know them by their index (see UpdateAllActors)
				anchorActorId = std::uint32_t(anchorPlayer->_playerIndex);
				anchorFound = true;
			} else {
				std::unique_lock lock(_lock);
				auto it = _remotingActors.find(e.Anchor);
				if (it != _remotingActors.end()) {
					anchorActorId = it->second.ActorID;
					anchorFound = true;
				}
			}
			if (!anchorFound) {
				return;
			}
			pos = e.Pos - e.Anchor->GetPos();
			if (auto* mpPlayer = runtime_cast<MpPlayer>(e.Anchor)) {
				if (auto peerDesc = mpPlayer->GetPeerDescriptor()) {
					excludedPeer = peerDesc->RemotePeer;
				}
			}
		}

		auto quantizeAngle = [](float angle) {
			float turns = angle / fTwoPi;
			turns -= std::floor(turns);
			return (std::uint16_t)(turns * 65535.0f + 0.5f);
		};

		MemoryStream packet(20);
		packet.WriteValue<std::uint8_t>((std::uint8_t)e.Kind);
		packet.WriteValue<std::uint8_t>((std::uint8_t)e.Look);
		packet.WriteVariableUint32(e.Depth);
		packet.WriteVariableInt32((std::int32_t)(pos.X * 10.0f));
		packet.WriteVariableInt32((std::int32_t)(pos.Y * 10.0f));
		packet.WriteValueAsLE<std::uint16_t>(quantizeAngle(e.AngleIn));
		packet.WriteValueAsLE<std::uint16_t>(quantizeAngle(e.AngleOut));
		packet.WriteValue<std::uint8_t>((std::uint8_t)std::clamp(e.Scale * 64.0f, 0.0f, 255.0f));
		// The ID of the actor it stays on plus one, 0 without one (the local player of the server is 0)
		packet.WriteVariableUint32(e.Anchor != nullptr ? anchorActorId + 1 : 0);

		Vector2f sourcePos = e.Pos;
		_networkManager->SendTo([this, sourcePos, excludedPeer](const Peer& peer) {
			if (excludedPeer && peer == excludedPeer) {
				return false;
			}
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized && IsRelevantToPeer(*peerDesc, sourcePos));
		}, NetworkChannel::UnreliableUpdates, (std::uint8_t)ServerPacketType::CreateEffect, packet);
	}

	void MpLevelHandler::ShowLevelText(StringView text, Actors::ActorBase* initiator)
	{
		if (initiator == nullptr || IsLocalPlayer(initiator)) {
			// Pass through only messages for local players
			LevelHandler::ShowLevelText(text, initiator);
		}
	}

	StringView MpLevelHandler::GetLevelText(std::uint32_t textId, std::int32_t index, std::uint32_t delimiter)
	{
		return LevelHandler::GetLevelText(textId, index, delimiter);
	}

	void MpLevelHandler::OverrideLevelText(std::uint32_t textId, StringView value)
	{
		LevelHandler::OverrideLevelText(textId, value);

		if (_isServer && !_isLocalSession) {
			std::uint32_t textLength = (std::uint32_t)value.size();

			MemoryStream packet(9 + textLength);
			packet.WriteValue<std::uint8_t>((std::uint8_t)LevelPropertyType::LevelText);
			packet.WriteVariableUint32(textId);
			packet.WriteVariableUint32(textLength);
			packet.Write(value.data(), textLength);

			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelLoaded);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
		}
	}

	void MpLevelHandler::LimitCameraView(Actors::Player* player, Vector2f playerPos, std::int32_t left, std::int32_t width)
	{
		if (_isServer && !_isLocalSession && player != nullptr && GetGameMode() != MpGameMode::Cooperation) {
			// Only cooperation goes through the level together
			LimitCameraViewOfPlayer(player, left, width);
			return;
		}

		std::int32_t prevLeft = _limitCameraLeft;
		std::int32_t prevWidth = _limitCameraWidth;

		_limitCameraLeft = left;
		_limitCameraWidth = width;

		LevelHandler::LimitCameraView(player, playerPos, left, width);

		if (_isServer && (prevLeft != _limitCameraLeft || prevWidth != _limitCameraWidth)) {
			for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
				if (peerDesc->RemotePeer && peerDesc->Player) {
					SendCameraLimit(*peerDesc, playerPos, left, width);
				}
			}

			if (player != nullptr && (left != 0 || width != 0)) {
				// The others come along as in splitscreen, a client only limits its view
				float rangeLeft, rangeRight;
				GetLimitedViewRange(left, width, rangeLeft, rangeRight);
				SmallVector<Actors::Player*, 0> distantPlayers;
				for (auto* other : _players) {
					if (other != player && !IsLocalPlayer(other) && other->_health > 0 && other->_playerType != PlayerType::Spectate &&
						(other->_pos.X < rangeLeft || other->_pos.X >= rangeRight) && (other->_pos - playerPos).Length() > 100.0f) {
						distantPlayers.push_back(other);
					}
				}
				for (auto* other : distantPlayers) {
					other->WarpToPosition(playerPos, WarpFlags::SkipWarpIn);
				}
			}
		}
	}

	Recti MpLevelHandler::GetBoundsOfPlayer(Actors::Player* player)
	{
		if (_isServer && !IsLocalPlayer(player)) {
			// The limit is the one of the players of this machine, a client keeps its player in its own
			Vector2i levelSize = _tileMap->GetLevelBounds();
			return Recti(0, 0, levelSize.X, levelSize.Y);
		}
		return LevelHandler::GetBoundsOfPlayer(player);
	}

	void MpLevelHandler::GetLimitedViewRange(std::int32_t limitLeft, std::int32_t limitWidth, float& left, float& right) const
	{
		// At least as wide as the view, see LevelHandler::LimitCameraView()
		float levelWidth = float(_tileMap->GetLevelBounds().X);
		right = (limitWidth > 0 ? float(limitLeft + limitWidth) : levelWidth);
		left = right - std::max<float>(right - float(limitLeft), float(DefaultWidth));
	}

	Vector2f MpLevelHandler::KeepInLimitedView(Vector2f pos)
	{
		if ((_limitCameraLeft == 0 && _limitCameraWidth == 0) || GetGameMode() != MpGameMode::Cooperation) {
			return pos;
		}
		float left, right;
		GetLimitedViewRange(_limitCameraLeft, _limitCameraWidth, left, right);
		if (pos.X < left || pos.X >= right) {
			for (auto* player : _players) {
				if (player->_health > 0 && player->_playerType != PlayerType::Spectate && player->_pos.X >= left && player->_pos.X < right) {
					return player->_pos;
				}
			}
			// Everybody left it or spectates, whoever comes now would be dragged to its edge
			LimitCameraView(nullptr, pos, 0, 0);
		}
		return pos;
	}

	void MpLevelHandler::RestoreCameraLimit(Actors::Player* player)
	{
		bool isShared = (GetGameMode() == MpGameMode::Cooperation);
		std::int32_t left = (isShared ? _limitCameraLeft : 0);
		std::int32_t width = (isShared ? _limitCameraWidth : 0);

		auto peerDesc = static_cast<MpPlayer*>(player)->GetPeerDescriptor();
		if (peerDesc != nullptr && peerDesc->RemotePeer) {
			// Always sent, the script can limit the view only on the client
			SendCameraLimit(*peerDesc, player->_pos, left, width);
		} else {
			LevelHandler::LimitCameraView(player, player->_pos, left, width);
		}
	}

	void MpLevelHandler::SendCameraLimit(PeerDescriptor& peerDesc, Vector2f playerPos, std::int32_t left, std::int32_t width)
	{
		if (auto* remotePlayer = runtime_cast<RemotePlayerOnServer>(peerDesc.Player)) {
			remotePlayer->LimitedViewLeft = left;
			remotePlayer->LimitedViewWidth = width;
		}

		MemoryStream packet(21);
		packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::LimitCameraView);
		packet.WriteVariableUint32(peerDesc.Player->_playerIndex);
		packet.WriteVariableInt32(left);
		packet.WriteVariableInt32(width);
		packet.WriteVariableInt32((std::int32_t)playerPos.X);
		packet.WriteVariableInt32((std::int32_t)playerPos.Y);
		_networkManager->SendTo(peerDesc.RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
	}

	void MpLevelHandler::LimitCameraViewOfPlayer(Actors::Player* player, std::int32_t left, std::int32_t width)
	{
		auto peerDesc = static_cast<MpPlayer*>(player)->GetPeerDescriptor();
		if (!_isServer || peerDesc == nullptr || !peerDesc->RemotePeer) {
			LevelHandler::LimitCameraView(player, player->_pos, left, width);
			return;
		}
		if (auto* remotePlayer = runtime_cast<RemotePlayerOnServer>(player)) {
			if ((left != 0 || width != 0) && remotePlayer->LimitedViewLeft == left && remotePlayer->LimitedViewWidth == width) {
				// Still on the event
				return;
			}
		}
		SendCameraLimit(*peerDesc, player->_pos, left, width);
	}

	void MpLevelHandler::OverrideCameraView(Actors::Player* player, CameraOverride modeX, float x, CameraOverride modeY, float y,
		bool centered, bool instant)
	{
		// TODO: Include this state in initial sync
		LevelHandler::OverrideCameraView(player, modeX, x, modeY, y, centered, instant);

		if (_isServer) {
			if (auto* mpPlayer = runtime_cast<RemotePlayerOnServer>(player)) {
				MemoryStream packet(14);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::OverrideCameraView);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteVariableInt32(modeX == CameraOverride::Fix ? (std::int32_t)(x * 100.0f) : 0);
				packet.WriteVariableInt32(modeY == CameraOverride::Fix ? (std::int32_t)(y * 100.0f) : 0);
				// Bit 0 is whether the position is the top left corner of the view, as it always was, the modes of the axes
				// and whether it's instant are in the bits above it (see OverrideCameraViewModes)
				packet.WriteValue<std::uint8_t>(std::uint8_t((centered ? 0 : 0x01) | (std::uint8_t(modeX) << 1) | (std::uint8_t(modeY) << 3) |
					(instant ? 0x20 : 0) | OverrideCameraViewModes));
				_networkManager->SendTo(mpPlayer->GetPeerDescriptor()->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::ShakeCameraView(Actors::Player* player, float duration)
	{
		LevelHandler::ShakeCameraView(player, duration);

		if (_isServer) {
			if (auto* mpPlayer = runtime_cast<RemotePlayerOnServer>(player)) {
				MemoryStream packet(9);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::ShakeCameraView);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteVariableInt32((std::int32_t)(duration * 100.0f));
				_networkManager->SendTo(mpPlayer->GetPeerDescriptor()->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}
	
	void MpLevelHandler::ShakeCameraViewNear(Vector2f pos, float duration)
	{
		// TODO: This should probably be client local
		LevelHandler::ShakeCameraViewNear(pos, duration);

		constexpr float MaxDistance = 800.0f;

		if (_isServer) {
			for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
				if (peerDesc->RemotePeer && peerDesc->Player && (peerDesc->Player->_pos - pos).Length() <= MaxDistance) {
					MemoryStream packet(9);
					packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::ShakeCameraView);
					packet.WriteVariableUint32(peerDesc->Player->_playerIndex);
					packet.WriteVariableInt32((std::int32_t)(duration * 100.0f));
					_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
				}
			}
		}
	}

	void MpLevelHandler::SetTrigger(std::uint8_t triggerId, bool newState)
	{
		LevelHandler::SetTrigger(triggerId, newState);

		if (_isServer && !_isLocalSession) {
			// Some triggers of the bottom row of the level differ per client
			for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
				if (peerDesc->LevelState < PeerLevelState::LevelSynchronized) {
					continue;
				}
				SendTriggerToPeer(peer, *peerDesc, triggerId, newState);
			}
		}
	}

	void MpLevelHandler::SendTriggerToPeer(const Peer& peer, const PeerDescriptor& peerDesc, std::uint8_t triggerId, bool state)
	{
		bool peerState = GetTriggerStateForPeer(peerDesc, triggerId, state);
		MemoryStream packet(2);
		packet.WriteValue<std::uint8_t>(triggerId);
		packet.WriteValue<std::uint8_t>(peerState);
		_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::SetTrigger, packet);
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			_scripts->AddTriggerToSandbox(peerDesc.ClientID, triggerId, peerState);
		}
#endif
	}

	void MpLevelHandler::SetWeather(WeatherType type, std::uint8_t intensity)
	{
		bool changed = (_weatherType != type || _weatherIntensity != intensity);

		LevelHandler::SetWeather(type, intensity);

		if (!changed) {
			// AreaWeather tiles are (re)activated whenever a player approaches them, so don't resend what the
			// clients already have
			return;
		}

		// Weather is purely cosmetic, but clients can't derive it themselves: AreaWeather tiles are activated by
		// EventMap::ProcessEvents(), which only ever runs on the server (see ProcessEvents), and scripts are
		// server-side too. Without this, a level that changes its weather mid-way keeps the weather it was loaded
		// with on every client. The current value is also part of the initial peer sync (see SynchronizePeers).
		if (_isServer && !_isLocalSession) {
			MemoryStream packet(3);
			packet.WriteValue<std::uint8_t>((std::uint8_t)LevelPropertyType::Weather);
			packet.WriteValue<std::uint8_t>((std::uint8_t)type);
			packet.WriteValue<std::uint8_t>(intensity);

			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelLoaded);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
		}
	}

	bool MpLevelHandler::BeginPlayMusic(StringView path, bool setDefault, bool forceReload)
	{
		bool success = LevelHandler::BeginPlayMusic(path, setDefault, forceReload);

		if (_isServer && !_isLocalSession) {
			std::uint8_t flags = 0;
			if (setDefault) flags |= 0x01;
			if (forceReload) flags |= 0x02;

			MemoryStream packet(6 + path.size());
			packet.WriteValue<std::uint8_t>((std::uint8_t)LevelPropertyType::Music);
			packet.WriteValue<std::uint8_t>(flags);
			packet.WriteVariableUint32((std::uint32_t)path.size());
			packet.Write(path.data(), (std::uint32_t)path.size());

			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
		}

		return success;
	}

	bool MpLevelHandler::PlayerActionPressed(Actors::Player* player, PlayerAction action, bool includeGamepads, bool& isGamepad)
	{
		if (_isServer) {
			if (auto* remotePlayerOnServer = runtime_cast<RemotePlayerOnServer>(player)) {
				// PlayerChangeWeaponRequest is sent from the client side everytime, suppress these actions on the server
				if (action == PlayerAction::ChangeWeapon || (action >= PlayerAction::SwitchToBlaster && action <= PlayerAction::SwitchToThunderbolt)) {
					return false;
				}

				if ((remotePlayerOnServer->PressedKeys & (1ull << (std::int32_t)action)) != 0) {
					isGamepad = (remotePlayerOnServer->PressedKeys & (1ull << (32 + (std::int32_t)action))) != 0;
					return true;
				}

				isGamepad = false;
				return false;
			}
		}

		return LevelHandler::PlayerActionPressed(player, action, includeGamepads, isGamepad);
	}

	bool MpLevelHandler::PlayerActionHit(Actors::Player* player, PlayerAction action, bool includeGamepads, bool& isGamepad)
	{
		if (_isServer) {
			if (auto* remotePlayerOnServer = runtime_cast<RemotePlayerOnServer>(player)) {
				// PlayerChangeWeaponRequest is sent from the client side everytime, suppress these actions on the server
				if (action == PlayerAction::ChangeWeapon || (action >= PlayerAction::SwitchToBlaster && action <= PlayerAction::SwitchToThunderbolt)) {
					return false;
				}

				if ((remotePlayerOnServer->PressedKeys & (1ull << (std::int32_t)action)) != 0 && (remotePlayerOnServer->PressedKeysLast & (1ull << (std::int32_t)action)) == 0) {
					isGamepad = (remotePlayerOnServer->PressedKeys & (1ull << (32 + (std::int32_t)action))) != 0;
					return true;
				}

				isGamepad = false;
				return false;
			}
		}

		return LevelHandler::PlayerActionHit(player, action, includeGamepads, isGamepad);
	}

	float MpLevelHandler::PlayerHorizontalMovement(Actors::Player* player)
	{
		if (_isServer) {
			if (auto* remotePlayerOnServer = runtime_cast<RemotePlayerOnServer>(player)) {
				if ((remotePlayerOnServer->PressedKeys & (1ull << (std::int32_t)PlayerAction::Left)) != 0) {
					return -1.0f;
				} else if ((remotePlayerOnServer->PressedKeys & (1ull << (std::int32_t)PlayerAction::Right)) != 0) {
					return 1.0f;
				} else {
					return 0.0f;
				}
			}
		}

		return LevelHandler::PlayerHorizontalMovement(player);
	}

	float MpLevelHandler::PlayerVerticalMovement(Actors::Player* player)
	{
		if (_isServer) {
			if (auto* remotePlayerOnServer = runtime_cast<RemotePlayerOnServer>(player)) {
				if ((remotePlayerOnServer->PressedKeys & (1ull << (std::int32_t)PlayerAction::Up)) != 0) {
					return -1.0f;
				} else if ((remotePlayerOnServer->PressedKeys & (1ull << (std::int32_t)PlayerAction::Down)) != 0) {
					return 1.0f;
				} else {
					return 0.0f;
				}
			}
		}

		return LevelHandler::PlayerVerticalMovement(player);
	}

	void MpLevelHandler::PlayerExecuteRumble(Actors::Player* player, StringView rumbleEffect)
	{
		if (_isServer) {
			if (auto* remotePlayerOnServer = runtime_cast<RemotePlayerOnServer>(player)) {
				// Ignore remote players
				return;
			}
		}

		return LevelHandler::PlayerExecuteRumble(player, rumbleEffect);
	}

	bool MpLevelHandler::SerializeResumableToStream(Stream& dest)
	{
		// Online multiplayer sessions cannot be resumed. Local splitscreen cooperation can be resumed just like
		// classic local co-op - it serializes in the base format and restores as a regular LevelHandler session.
		// Competitive local modes are not resumable.
		if (!IsLocalSession() || GetGameMode() != MpGameMode::Cooperation) {
			return false;
		}

		return LevelHandler::SerializeResumableToStream(dest);
	}

	void MpLevelHandler::OnAdvanceDestructibleTileAnimation(std::int32_t tx, std::int32_t ty, std::int32_t amount)
	{
		if (_isServer && !_isLocalSession) {
			// Not by how much, the client of the player who stands on a collapsing tile advances it too
			MemoryStream packet(12);
			packet.WriteVariableInt32(tx);
			packet.WriteVariableInt32(ty);
			packet.WriteVariableInt32(TileMap()->GetDestructibleTileFrame(tx, ty));

			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::AdvanceTileAnimation, packet);
		}
	}

	StringView MpLevelHandler::GetLevelDisplayName() const
	{
		return _levelDisplayName;
	}

	MpGameMode MpLevelHandler::GetGameMode() const
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		return serverConfig.GameMode;
	}
	IGameMode* MpLevelHandler::GetActiveGameMode() const
	{
		return _gameMode.get();
	}

	bool MpLevelHandler::DrawActiveGameModeHUD(IGameModeHUD& hud, Actors::Player* player, const Rectf& view)
	{
		if (_gameMode == nullptr) {
			return false;
		}

		_gameMode->OnDrawHUD(*this, hud, player, view);
		return true;
	}

	const ServerConfiguration& MpLevelHandler::GetServerConfiguration() const
	{
		return _networkManager->GetServerConfiguration();
	}

	ArrayView<Actors::Player* const> MpLevelHandler::GetPlayers() const
	{
		return LevelHandler::GetPlayers();
	}

	MpPlayerState& MpLevelHandler::GetPlayerState(Actors::Player* player)
	{
		return *static_cast<MpPlayer*>(player)->GetPeerDescriptor();
	}

	bool MpLevelHandler::IsSpectating(Actors::Player* player) const
	{
		return (static_cast<MpPlayer*>(player)->GetPeerDescriptor()->IsSpectating != SpectateMode::None);
	}

	bool MpLevelHandler::IsSpectatingByChoice(Actors::Player* player) const
	{
		return ((static_cast<MpPlayer*>(player)->GetPeerDescriptor()->IsSpectating & SpectateMode::Mask) == SpectateMode::Requested);
	}

	std::uint8_t MpLevelHandler::GetCtfFlagStateCount() const
	{
		return (std::uint8_t)_ctfFlagStates.size();
	}

	std::uint8_t MpLevelHandler::GetCtfFlagState(std::uint8_t team) const
	{
		return _ctfFlagStates[team].State;
	}

	Vector2f MpLevelHandler::GetSpawnPoint(Actors::Player* player)
	{
		auto peerDesc = static_cast<MpPlayer*>(player)->GetPeerDescriptor();
		return GetSpawnPoint(peerDesc->PreferredPlayerType, peerDesc->Team);
	}

	Vector2f MpLevelHandler::GetRespawnPos(Actors::Player* player) const
	{
		return player->_checkpointPos;
	}

	float MpLevelHandler::GetElapsedFrames() const
	{
		return LevelHandler::GetElapsedFrames();
	}

	void MpLevelHandler::EndGame(Actors::Player* winner)
	{
		EndGame(static_cast<MpPlayer*>(winner));
	}

	StringView MpLevelHandler::GetPlayerName(Actors::Player* player)
	{
		return static_cast<MpPlayer*>(player)->GetPeerDescriptor()->PlayerName;
	}

	Actors::Player* MpLevelHandler::FindPlayerByIndex(std::uint32_t playerIndex)
	{
		for (auto* player : _players) {
			if ((std::uint32_t)player->_playerIndex == playerIndex) {
				return player;
			}
		}
		return nullptr;
	}

	Vector2f MpLevelHandler::GetTeamBasePosition(std::uint8_t team)
	{
		Vector2f bases[MaxTeamCount];
		ResolveTeamBases(bases);
		return bases[team < MaxTeamCount ? team : 0];
	}

	void MpLevelHandler::SyncPlayerModeState(Actors::Player* player)
	{
		if (!_isServer) {
			return;
		}

		// The role may force a color, e.g. of a zombie
		player->RefreshColorPalette();
		BroadcastPlayerModeState(static_cast<MpPlayer*>(player));
	}

	void MpLevelHandler::BroadcastPlayerModeState(MpPlayer* mpPlayer)
	{
		if (_isLocalSession) {
			return;
		}

		auto peerDesc = mpPlayer->GetPeerDescriptor();

		MemoryStream packet(24);
		packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::ModeState);
		packet.WriteVariableUint32(mpPlayer->_playerIndex);
		packet.WriteValue<std::uint8_t>(peerDesc->ModeFlags);
		packet.WriteVariableUint32(peerDesc->ModePoints);
		packet.WriteVariableUint32(peerDesc->ModeCarried);
		packet.WriteVariableInt32(peerDesc->ModeLives);

		_networkManager->SendTo([this](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
	}

	SmallVectorImpl<GameModeObject>& MpLevelHandler::GetGameModeObjects()
	{
		return _gameModeObjects;
	}

	std::uint32_t MpLevelHandler::CreateGameModeObjectId()
	{
		return ++_lastGameModeObjectId;
	}

	void MpLevelHandler::SyncGameModeObjects()
	{
		if (!_isServer || _isLocalSession) {
			// The visuals of a local session read the objects directly
			return;
		}

		MemoryStream packet(4 + _gameModeObjects.size() * 24);
		packet.WriteVariableUint32((std::uint32_t)_gameModeObjects.size());
		for (const auto& obj : _gameModeObjects) {
			packet.WriteVariableUint32(obj.Id);
			packet.WriteValue<std::uint8_t>((std::uint8_t)obj.Type);
			packet.WriteValue<std::uint8_t>(obj.Team);
			packet.WriteValue<std::uint8_t>(obj.CapturingTeam);
			packet.WriteValue<std::uint8_t>(obj.Progress);
			packet.WriteValue<std::int8_t>(obj.Direction);
			packet.WriteVariableInt32((std::int32_t)obj.Pos.X);
			packet.WriteVariableInt32((std::int32_t)obj.Pos.Y);
			packet.WriteVariableUint32(obj.CarrierPlayerIndex);
			std::uint8_t nameLength = (std::uint8_t)std::min<std::size_t>(obj.Name.size(), 255);
			packet.WriteValue<std::uint8_t>(nameLength);
			packet.Write(obj.Name.data(), nameLength);
		}

		_networkManager->SendTo([this](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::SyncGameModeObjects, packet);
	}

	void MpLevelHandler::FindEventPositions(EventType eventType, SmallVectorImpl<Pair<Vector2f, std::uint16_t>>& positions)
	{
		_eventMap->ForEachEvent([&](Events::EventMap::EventTile& e, std::int32_t x, std::int32_t y) {
			if (e.Event == eventType) {
				positions.push_back(pair(Vector2f(x * Tiles::TileSet::DefaultTileSize + Tiles::TileSet::DefaultTileSize / 2,
					y * Tiles::TileSet::DefaultTileSize + Tiles::TileSet::DefaultTileSize / 2), (std::uint16_t)(e.EventParams[0] | (e.EventParams[1] << 8))));
			}
			return true;
		}, true);
	}

	void MpLevelHandler::FindCapturePoints(SmallVectorImpl<GameModes::CapturePointInfo>& points)
	{
		SmallVector<Events::EventMap::DifficultyEventInfo, 0> events;
		_eventMap->CollectEasyOrHardEvents(events);
		// Ordered from top to bottom and then from left to right
		nCine::sort(events.begin(), events.end(), [](const auto& a, const auto& b) {
			return (a.Tile.Y != b.Tile.Y ? a.Tile.Y < b.Tile.Y : a.Tile.X < b.Tile.X);
		});
		for (const auto& e : events) {
			auto& point = points.emplace_back();
			point.Pos = Vector2f(e.Tile.X * Tiles::TileSet::DefaultTileSize + Tiles::TileSet::DefaultTileSize / 2,
				e.Tile.Y * Tiles::TileSet::DefaultTileSize + Tiles::TileSet::DefaultTileSize / 2);
			point.Direction = (e.Difficulty == 1 ? 1 : -1);
			if (e.Event == EventType::AreaText) {
				point.Name = GetLevelText(e.Params[0]);
			}
		}
	}

	void MpLevelHandler::FindSpawnPoints(SmallVectorImpl<Vector2f>& positions)
	{
		for (const auto& spawnPoint : _multiplayerSpawnPoints) {
			positions.push_back(spawnPoint.Pos);
		}
		if (positions.empty()) {
			positions.push_back(GetSpawnPoint(PlayerType::Jazz, 0));
		}
	}

	void MpLevelHandler::FindOriginalEvents(std::uint8_t jj2EventId, SmallVectorImpl<Pair<Vector2i, std::uint32_t>>& events)
	{
		// See Compatibility::EventConverter::MakePassthroughEvent()
		_eventMap->ForEachEvent([&](Events::EventMap::EventTile& e, std::int32_t x, std::int32_t y) {
			if (e.Event == EventType::PassthroughEvent && e.EventParams[0] == jj2EventId) {
				std::uint32_t params = (std::uint32_t)e.EventParams[1] | ((std::uint32_t)e.EventParams[2] << 8) | ((std::uint32_t)e.EventParams[3] << 16);
				events.push_back(pair(Vector2i(x, y), params));
			}
			return true;
		}, false);
	}

	void MpLevelHandler::WarpPlayer(Actors::Player* player, Vector2f pos)
	{
		player->WarpToPosition(pos, WarpFlags::Default);
	}

	std::int32_t MpLevelHandler::CountPlayersWithRole(GameModes::PlayerModeFlags flag, std::uint8_t team)
	{
		std::int32_t count = 0;
		for (auto* player : _players) {
			auto peerDesc = static_cast<MpPlayer*>(player)->GetPeerDescriptor();
			if (peerDesc->Team == team && player->_playerType != PlayerType::Spectate &&
				(flag == GameModes::PlayerModeFlags::None || (peerDesc->ModeFlags & (std::uint8_t)flag) != 0)) {
				count++;
			}
		}
		if (!_isServer) {
			for (auto& [actorId, playerName] : _playerNames) {
				if (playerName.Team == team && !playerName.IsSpectating &&
					(flag == GameModes::PlayerModeFlags::None || (playerName.ModeFlags & (std::uint8_t)flag) != 0)) {
					count++;
				}
			}
		}
		return count;
	}

	bool MpLevelHandler::FindPlayerWithRole(GameModes::PlayerModeFlags flag, Vector2f& pos)
	{
		for (auto* player : _players) {
			auto peerDesc = static_cast<MpPlayer*>(player)->GetPeerDescriptor();
			if ((peerDesc->ModeFlags & (std::uint8_t)flag) != 0 && player->_health > 0) {
				pos = player->_pos;
				return true;
			}
		}
		if (!_isServer) {
			for (auto& [actorId, playerName] : _playerNames) {
				if ((playerName.ModeFlags & (std::uint8_t)flag) == 0) {
					continue;
				}
				std::unique_lock lock(_lock);
				auto it = _remoteActors.find(actorId);
				if (it != _remoteActors.end()) {
					pos = it->second->GetPos();
					return true;
				}
			}
		}
		return false;
	}

	bool MpLevelHandler::IsOvertime() const
	{
		return _modeOvertime;
	}

	bool MpLevelHandler::CanStartOvertime() const
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		return (!_modeOvertime && serverConfig.GetOvertimeSecs() > 0);
	}

	std::uint32_t MpLevelHandler::GetOvertimeScoreCap() const
	{
		return _overtimeScoreCap;
	}

	void MpLevelHandler::SetOvertimeScoreCap(std::uint32_t score)
	{
		_overtimeScoreCap = score;
		ShowAlertToAllPlayers(ServerMessage(ServerMessageType::FirstToReachPointsWins, score));
	}

	bool MpLevelHandler::CanFreezeActor(Actors::ActorBase* actor, Actors::ActorBase* shooter)
	{
		if (_gameMode == nullptr) {
			return true;
		}
		auto* shooterPlayer = runtime_cast<MpPlayer>(shooter);
		return _gameMode->CanFreezeActor(*this, actor, shooterPlayer);
	}

	bool MpLevelHandler::CanPlayersPush(Actors::Player* a, Actors::Player* b)
	{
		// An explicit setting wins outright, in whatever mode. Left unset, the game mode decides.
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.PlayerCollisionSet) {
			return serverConfig.PlayerCollision;
		}
		// Measured in JJ2+: teammates pass through each other, unless friendly fire lets them hurt each other
		if (IsTeamGameMode(serverConfig.GameMode) && !serverConfig.FriendlyFire &&
			static_cast<MpPlayer*>(a)->GetPeerDescriptor()->Team == static_cast<MpPlayer*>(b)->GetPeerDescriptor()->Team) {
			return false;
		}
		return (_gameMode == nullptr || _levelState != LevelState::Running || _gameMode->CanPlayersPush(*this, a, b));
	}

	void MpLevelHandler::KillPlayer(Actors::Player* player)
	{
		auto* playerOnServer = static_cast<PlayerOnServer*>(player);
		playerOnServer->_lastAttacker = nullptr;
		_killingPlayer = true;
		playerOnServer->TakeDamage(INT32_MAX, 0.0f, true);
		_killingPlayer = false;
	}

	std::int32_t MpLevelHandler::GetPlayerGemCount(Actors::Player* player)
	{
		std::int32_t count = 0;
		for (std::int32_t gems : player->_inventory.Gems) {
			count += gems;
		}
		return count;
	}

	void MpLevelHandler::ClearPlayerGems(Actors::Player* player)
	{
		auto* mpPlayer = static_cast<MpPlayer*>(player);
		auto peerDesc = mpPlayer->GetPeerDescriptor();

		for (std::uint8_t gemType = 0; gemType < 4; gemType++) {
			if (player->_inventory.Gems[gemType] == 0) {
				continue;
			}
			player->_inventory.Gems[gemType] = 0;
			player->_inventoryCheckpoint.Gems[gemType] = 0;

			if (peerDesc->RemotePeer) {
				MemoryStream packet(10);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Gems);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValue<std::uint8_t>(gemType);
				packet.WriteVariableInt32(0);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::AddPlayerGems(Actors::Player* player, std::int32_t count)
	{
		// Through the player, so the change is synchronized and reported to the game mode as a pickup is
		player->AddGems(0, count);
	}

	void MpLevelHandler::SpawnGems(Vector2f pos, std::int32_t count, Actors::Player* owner)
	{
		std::uint8_t ownerId = (owner != nullptr ? (std::uint8_t)(owner->_playerIndex + 1) : 0);
		for (std::int32_t i = 0; i < count; i++) {
			float dir = (Random().NextBool() ? -1.0f : 1.0f);
			float force = Random().NextFloat(10.0f, 20.0f);
			Vector3i spawnPos = Vector3i((std::int32_t)pos.X, (std::int32_t)pos.Y, MainPlaneZ);
			std::uint8_t spawnParams[Events::EventSpawner::SpawnParamsSize] = { 0, 0x04, ownerId };
			auto actor = _eventSpawner.SpawnEvent(EventType::Gem, spawnParams, Actors::ActorState::None, spawnPos);
			if (actor != nullptr) {
				actor->AddExternalForce(dir * force, force);
				AddActor(actor);
			}
		}
	}

	void MpLevelHandler::SetPlayerOut(Actors::Player* player, bool out)
	{
		// Switching to spectate mode replaces the actor, which mutates _players, so it's deferred to the end of the
		// frame and the player is looked up again there
		auto playerIndex = player->_playerIndex;
		InvokeAsync([this, playerIndex, out]() {
			for (auto* candidate : _players) {
				auto* mpPlayer = static_cast<MpPlayer*>(candidate);
				if (mpPlayer->_playerIndex != playerIndex) {
					continue;
				}
				auto peerDesc = mpPlayer->GetPeerDescriptor();
				if (out && peerDesc->IsSpectating == SpectateMode::None) {
					SetPlayerSpectateMode(mpPlayer, SpectateMode::Forced);
				} else if (!out && (peerDesc->IsSpectating & SpectateMode::Mask) == SpectateMode::Forced) {
					SetPlayerSpectateMode(mpPlayer, SpectateMode::None);
				}
				break;
			}
		});
	}

	bool MpLevelHandler::CanPlayerDamagePlayer(Actors::Player* victim, Actors::Player* attacker)
	{
		if (victim == attacker) {
			return false;
		}

		auto victimDesc = static_cast<MpPlayer*>(victim)->GetPeerDescriptor();
		auto attackerDesc = static_cast<MpPlayer*>(attacker)->GetPeerDescriptor();
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (!serverConfig.FriendlyFire && victimDesc->Team == attackerDesc->Team) {
			return false;
		}

		return (_gameMode == nullptr || _gameMode->CanDamagePlayer(*this, victim, attacker));
	}

	std::int32_t MpLevelHandler::GetPlayerDamage(Actors::Player* victim, Actors::Player* attacker, std::int32_t amount)
	{
		if (_gameMode == nullptr || _levelState != LevelState::Running) {
			return amount;
		}
		// All shots do 1 more heart of damage, also in the overtime of some modes
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.AmplifyDamage || (_modeOvertime && _gameMode->HasDamageAmplifierInOvertime())) {
			amount++;
		}
		return _gameMode->GetDamage(*this, victim, attacker, amount);
	}

	void MpLevelHandler::HandlePlayerHitByPlayer(Actors::Player* victim, Actors::Player* attacker)
	{
		if (_gameMode != nullptr && _levelState == LevelState::Running) {
			_gameMode->OnPlayerHit(*this, victim, attacker);
		}
	}

	void MpLevelHandler::ApplySelfDeathPenalty(MpPlayer* player)
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		auto peerDesc = player->GetPeerDescriptor();
		MpGameMode gameMode = serverConfig.GameMode;

		bool scoresPoints = (gameMode == MpGameMode::RoastTag || gameMode == MpGameMode::Pestilence ||
			gameMode == MpGameMode::ExtendedLastRabbitStanding || gameMode == MpGameMode::HeadHunters);
		std::uint32_t& score = (scoresPoints ? peerDesc->ModePoints : peerDesc->Kills);

		// As measured in JJ2+, a pit always costs an own roast, unless the mode counts lives
		bool isPit = (player->_inDeathEvent && gameMode != MpGameMode::Cooperation &&
			gameMode != MpGameMode::LastRabbitStanding && gameMode != MpGameMode::TeamLastRabbitStanding);
		if (isPit) {
			// With nothing to lose, the player comes back with 1 health instead
			bool losesHealth = (gameMode == MpGameMode::TeamBattle ? GetTeamScore(peerDesc->Team) == 0
				: score == 0 && (gameMode == MpGameMode::Battle || gameMode == MpGameMode::RoastTag || gameMode == MpGameMode::Pestilence));
			if (losesHealth) {
				static_cast<PlayerOnServer*>(player)->_respawnHealth = 1;
			}
		}

		if (serverConfig.PunishSelfDeaths && IsTeamGameMode(gameMode)) {
			ApplyDeathPenalty(peerDesc->Team, serverConfig.SelfDeathCostsTeamPoint, true);
		}
		if (score == 0 || (!isPit && (!serverConfig.PunishSelfDeaths || IsTeamGameMode(gameMode)))) {
			return;
		}

		score--;
		if (scoresPoints) {
			SyncPlayerModeState(player);
		} else if (peerDesc->RemotePeer) {
			MemoryStream packet(9);
			packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Kills);
			packet.WriteVariableUint32(player->_playerIndex);
			packet.WriteVariableUint32(peerDesc->Kills);
			_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
		}
	}

	void MpLevelHandler::ApplyDeathPenalty(std::uint8_t team, bool ownTeamLoses, bool enabled)
	{
		// Either the own team loses a point, or every other team gains one
		if (!enabled || team >= MaxTeamCount) {
			return;
		}
		if (ownTeamLoses) {
			if (_teamKills[team] > 0) {
				_teamKills[team]--;
			}
		} else {
			std::uint8_t teamCount = GetTeamCount();
			for (std::uint8_t other = 0; other < teamCount; other++) {
				if (other != team) {
					_teamKills[other]++;
				}
			}
		}
	}

	bool MpLevelHandler::HandlePlayerHazardDeath(Actors::Player* player)
	{
		if (_killingPlayer || _gameMode == nullptr || _levelState != LevelState::Running ||
			!_gameMode->PreventsHazardDeath(*this, player)) {
			return false;
		}
		// The hazard fires every frame until the warp below moves the player out of it
		if (player->_currentTransition != nullptr && (player->_currentTransition->State == AnimState::TransitionWarpIn ||
			player->_currentTransition->State == AnimState::TransitionWarpInFreefall)) {
			return true;
		}
		// Kept alive at 1 heart, out of the hazard
		player->_health = 1;
		HandlePlayerSetHealth(player, 1);
		player->WarpToPosition(GetSpawnPoint(player), WarpFlags::Default);
		return true;
	}

	std::int32_t MpLevelHandler::GetDefaultPlayerHealth() const
	{
		// As measured in JJ2+, 3 hearts in every mode with flags or teams (races and treasure hunts have no limit)
		return (IsTeamGameMode(_networkManager->GetServerConfiguration().GameMode) ? 3 : 5);
	}

	bool MpLevelHandler::IsPlayerEliminated(MpPlayer* player)
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		auto peerDesc = player->GetPeerDescriptor();
		if (serverConfig.Elimination && serverConfig.GameMode != MpGameMode::Cooperation && peerDesc->Deaths >= serverConfig.TotalKills) {
			return true;
		}
		return (_gameMode != nullptr && _gameMode->IsEliminated(*this, player));
	}

	std::uint32_t MpLevelHandler::GetPlayerRoundScore(MpPlayer* player)
	{
		if (_gameMode != nullptr) {
			return _gameMode->GetRoundScore(*this, player);
		}
		return player->GetPeerDescriptor()->Kills;
	}

	std::uint32_t MpLevelHandler::GetTotalLaps() const
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		return serverConfig.TotalLaps;
	}

	bool MpLevelHandler::SetGameMode(MpGameMode value)
	{
		if (!_isServer) {
			return false;
		}

		LOGI("Game mode set to {}", NetworkManager::GameModeToString(value));

		auto& serverConfig = _networkManager->GetServerConfiguration();
		serverConfig.GameMode = value;

		if (_isLocalSession && value != MpGameMode::Cooperation) {
			// As if the menu started it, a player without any wouldn't come back after its death
			for (auto* player : _players) {
				player->_lives = PlayerCarryOver::InfiniteLives;
			}
		}

		if (_levelState == LevelState::Ending) {
			// Everybody looks at the results on a faded out level, it has to be loaded again
			return RestartRound({});
		}

		ApplyGameModeToAllPlayers(serverConfig.GameMode);
		SynchronizeGameMode();

		// The level didn't change, but the new mode may need the track (the race ranking, or the minimap) and a
		// different one - a lap in race modes, the way to the exit otherwise - so it's recomputed and re-synced to
		// all clients (the per-peer sync only happens on level load)
		_trackCheckpointsBuilt = false;
		if (IsTrackNeeded()) {
			BuildTrackCheckpoints();
		}

		// Re-synced on every switch, because whether the minimap is allowed depends on the game mode too. Send the
		// geometry only if the minimap is allowed; otherwise send an empty set to clear any minimap the clients may
		// have had (the ranking still uses the checkpoints server-side)
		if (!_isLocalSession) {
			bool allowMinimap = IsMinimapAllowed();
			MemoryStream packet(24 + _orderedRaceCheckpoints.size() * 9 + _raceStartMarkers.size() * 8);
			packet.WriteVariableInt32(_minimapBoundsMin.X);
			packet.WriteVariableInt32(_minimapBoundsMin.Y);
			packet.WriteVariableInt32(_minimapBoundsMax.X);
			packet.WriteVariableInt32(_minimapBoundsMax.Y);
			packet.WriteVariableUint32(allowMinimap ? (std::uint32_t)_orderedRaceCheckpoints.size() : 0);
			if (allowMinimap) {
				for (const auto& cp : _orderedRaceCheckpoints) {
					packet.WriteVariableInt32(cp.Tile.X);
					packet.WriteVariableInt32(cp.Tile.Y);
					packet.WriteVariableUint32(cp.Order);
					packet.WriteValue<std::uint8_t>(cp.Group);
				}
			}
			packet.WriteVariableUint32(allowMinimap ? (std::uint32_t)_raceStartMarkers.size() : 0);
			if (allowMinimap) {
				for (const auto& m : _raceStartMarkers) {
					packet.WriteVariableInt32(m.X);
					packet.WriteVariableInt32(m.Y);
				}
			}

			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState != PeerLevelState::Unknown);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::SyncMinimapTrack, packet);
		}

		// When switching AWAY from Capture The Flag, destroy any existing flags (BuildCtfBases() self-guards and
		// returns early in non-CTF modes). When switching TO CTF, the flags are (re)built at round start in
		// ResetAllPlayerStats() so the spawn reaches all currently-synchronized players.
		if (!UsesCtfFlags(serverConfig.GameMode)) {
			BuildCtfBases();
		}
		// Objects of the previous mode are gone, the new mode builds its own when the round starts
		ClearGameModeObjects();

		if (serverConfig.GameMode != MpGameMode::Cooperation) {
			_levelState = LevelState::Countdown3;
			_gameTimeLeft = FrameTimer::FramesPerSecond;
			SetControllableToAllPlayers(false);
			WarpAllPlayersToStart();
			ResetAllPlayerStats();
			static_cast<UI::Multiplayer::MpHUD*>(_hud.get())->ShowCountdown(3);
			SendLevelStateToAllPlayers();
		}

		return true;
	}

	bool MpLevelHandler::SynchronizeGameMode()
	{
		if (!_isServer) {
			return false;
		}

		auto& serverConfig = _networkManager->GetServerConfiguration();

		if (_autoWeightTreasure && (serverConfig.GameMode == MpGameMode::TreasureHunt || serverConfig.GameMode == MpGameMode::TeamTreasureHunt)) {
			std::int32_t playerCount = (std::int32_t)_players.size();
			if (playerCount > 0) {
				// Take 80% of all the treasure and divide it by clamped number of players
				serverConfig.TotalTreasureCollected = (_totalTreasureCount * 8) / (10 * std::max<std::int32_t>(playerCount, 3));
				// Round to multiples of 5
				serverConfig.TotalTreasureCollected = (std::int32_t)roundf(serverConfig.TotalTreasureCollected / 5.0f) * 5;
				if (serverConfig.TotalTreasureCollected < 20) {
					serverConfig.TotalTreasureCollected = std::min<std::int32_t>(20, _totalTreasureCount);
				}
				_autoTreasureTarget = serverConfig.TotalTreasureCollected;
			}
		}

		std::uint8_t flags = 0;
		if (_isReforged) {
			flags |= 0x01;
		}
		if (serverConfig.AllowLedgeClimb) {
			flags |= 0x02;
		}
		if (serverConfig.Elimination) {
			flags |= 0x04;
		}
		if (serverConfig.EnableSpectate) {
			flags |= 0x08;
		}
		// The resolved value, so a client does not have to know whether it was configured or inferred
		if (IsPlayerStackingEnabled()) {
			flags |= 0x10;
		}
		if (serverConfig.AllowTeamSelection) {
			flags |= 0x20;
		}
		if (serverConfig.FriendlyFire) {
			flags |= 0x40;
		}
		if (serverConfig.AutoBalanceTeams) {
			flags |= 0x80;
		}
		// Appended after the rest, a client that doesn't know them stops reading before; resolved as the stacking
		std::uint8_t flags2 = 0;
		if (IsExtendedViewAllowed()) {
			flags2 |= 0x01;
		}

		for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
			// Local splitscreen players read the game mode straight from the server configuration
			if (_isLocalSession || peerDesc->LevelState < PeerLevelState::LevelSynchronized) {
				continue;
			}

			MemoryStream packet(28);
			packet.WriteValue<std::uint8_t>((std::uint8_t)LevelPropertyType::GameMode);
			packet.WriteValue<std::uint8_t>(flags);
			packet.WriteValue<std::uint8_t>((std::uint8_t)serverConfig.GameMode);
			packet.WriteValue<std::uint8_t>(GetTeamCount());
			packet.WriteValue<std::uint8_t>(peerDesc->Team);
			packet.WriteValue<std::uint8_t>(serverConfig.AllowedPlayerTypes);
			packet.WriteVariableInt32(serverConfig.InitialPlayerHealth);
			packet.WriteVariableUint32(serverConfig.MaxGameTimeSecs);
			packet.WriteVariableUint32(serverConfig.TotalKills);
			packet.WriteVariableUint32(serverConfig.TotalLaps);
			packet.WriteVariableUint32(serverConfig.TotalTreasureCollected);
			packet.WriteValue<std::uint8_t>(serverConfig.ColorizePlayersByTeam ? 1 : 0);
			packet.WriteValue<std::uint8_t>(flags2);

			_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
		}

		// Push initial team scores so the HUD shows them from the start of the round
		SyncTeamScores();

		return true;
	}

	void MpLevelHandler::RequestChangeTeam(std::uint8_t team)
	{
		if (_isServer) {
			// Host applies the change directly
			for (auto& [playerPeer, peerDesc] : _networkManager->GetPeers()) {
				if (!peerDesc->RemotePeer && peerDesc->Player) {
					ChangePlayerTeam(peerDesc->Player, team, false);
					break;
				}
			}
			return;
		}

		MemoryStream packet(1);
		packet.WriteValue<std::uint8_t>(team);
		_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::PlayerChangeTeamRequest, packet);
	}

	MpPlayer* MpLevelHandler::GetWeaponOwner(Actors::ActorBase* actor)
	{
		if (auto* player = runtime_cast<MpPlayer>(actor)) {
			return player;
		} else if (auto* shotBase = runtime_cast<Actors::Weapons::ShotBase>(actor)) {
			return static_cast<MpPlayer*>(shotBase->GetOwner());
		} else if (auto* tnt = runtime_cast<Actors::Weapons::TNT>(actor)) {
			return static_cast<MpPlayer*>(tnt->GetOwner());
		} else {
			return nullptr;
		}
	}

	bool MpLevelHandler::ProcessCommand(const Peer& peer, StringView line, AdminRights rights)
	{
		char infoBuffer[256];

		auto* administration = _networkManager->GetAdministration();
		AdminActor actor{ "Server"_s, rights, {} };
		if (peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			if (peerDesc == nullptr) {
				// Whoever typed it left meanwhile, and without an ID it would come from whoever runs the server
				return true;
			}
			actor.Name = peerDesc->PlayerName;
			actor.UniquePlayerId = ServerAdministration::GetPlayerId(*peerDesc);
		}

		bool isLogged = false;
		auto isAllowed = [this, &peer, &actor, &isLogged, administration, line](AdminRights required) {
			if (HasAdminRights(actor.Rights, required)) {
				if (peer && administration != nullptr && !isLogged) {
					isLogged = true;
					administration->LogAction(actor, format("used {}", line));
				}
				return true;
			}
			SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::CommandNotAllowed));
			return false;
		};

		auto canActAgainst = [this, &peer, rights](const PeerDescriptor& targetDesc) {
			if (ServerAdministration::CanActAgainst(rights, targetDesc)) {
				return true;
			}
			SendMessage(peer, UI::MessageLevel::Error, "This would affect an admin with rights you don't have"_s);
			return false;
		};

		// By a name or # and a number, the name can belong to more players, maybe on purpose
		auto findPlayer = [this, &peer](StringView value) {
			std::shared_ptr<PeerDescriptor> result;
			StringView number = value.exceptPrefix(value.hasPrefix('#') ? 1 : 0);
			bool isNumber = (value.hasPrefix('#') && !number.empty() && std::all_of(number.begin(), number.end(), [](char c) { return (c >= '0' && c <= '9'); }));
			std::int32_t playerIndex = (isNumber ? std::int32_t(stou32(number.data(), number.size())) : -1);
			for (auto& [playerPeer, peerDesc] : _networkManager->GetPeers()) {
				if (playerIndex >= 0 ? (peerDesc->Player == nullptr || peerDesc->Player->_playerIndex != playerIndex) : (peerDesc->PlayerName != value)) {
					continue;
				}
				if (result != nullptr) {
					SendMessage(peer, UI::MessageLevel::Error, "There are more players with this name, use # and the number from /players"_s);
					return std::shared_ptr<PeerDescriptor>{};
				}
				result = peerDesc;
			}
			if (result == nullptr) {
				SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::PlayerNotFound));
			}
			return result;
		};

		// Commands of the game mode itself, e.g. /release in Jailbreak
		if (HasAdminRights(rights, AdminRights::Rounds) && _gameMode != nullptr && line.hasPrefix('/') && _gameMode->ProcessCommand(*this, line.exceptPrefix(1))) {
			isAllowed(AdminRights::Rounds);
			return true;
		}

		if (administration != nullptr && AdminCommands(*this, *_networkManager, peer, actor).Process(line)) {
			return true;
		}

		if (line == "/endpoints"_s) {
			if (isAllowed(AdminRights::Config)) {
				auto endpoints = _networkManager->GetServerEndpoints();
				for (const auto& endpoint : endpoints) {
					SendMessage(peer, UI::MessageLevel::Confirm, endpoint);
				}
				auto& serverConfig = _networkManager->GetServerConfiguration();
				for (const auto& addressOverride : serverConfig.ServerAddressOverrides) {
					StringView address; std::uint16_t port;
					if (!NetworkManagerBase::TrySplitAddressAndPort(addressOverride, address, port)) {
						continue;
					}
					if (port == 0) {
						port = serverConfig.ServerPort;
					}
					// Bare IPv6 address must be enclosed in brackets, otherwise the appended port can't be told apart from it
					std::size_t length = (address.contains(':')
						? formatInto(infoBuffer, "[{}]:{} (Override)", address, port)
						: formatInto(infoBuffer, "{}:{} (Override)", address, port));
					SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
				}
				return true;
			}
		} else if (line == "/info"_s) {
			auto& serverConfig = _networkManager->GetServerConfiguration();

			std::size_t length = formatInto(infoBuffer, "Server: {}{}", serverConfig.ServerName, serverConfig.IsPrivate ? " (Private)" : "");
			SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
			length = formatInto(infoBuffer, "Current level: \"{}\" ({}{}{})",
				_levelName, NetworkManager::GameModeToString(serverConfig.GameMode),
				serverConfig.Elimination ? "/Elimination" : "", _isReforged ? "/Reforged" : "");
			SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
			length = formatInto(infoBuffer, "Players: {}/{}",
				(std::uint32_t)_networkManager->GetPeerCount(), serverConfig.MaxPlayerCount);
			SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
			if (!_players.empty()) {
				length = formatInto(infoBuffer, "Server load: {:.1f} ms ({:.1f})",
					(theApplication().GetFrameTimer().GetLastFrameDuration() * 1000.0f), theApplication().GetFrameTimer().GetAverageFps());
			} else {
				length = formatInto(infoBuffer, "Server load: - ms");
			}
			SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });

			auto uptimeSecs = (DateTime::UtcNow().ToUnixMilliseconds() / 1000) - (std::int64_t)serverConfig.StartUnixTimestamp;
			auto hours = (std::int32_t)(uptimeSecs / 3600);
			auto minutes = (std::int32_t)(uptimeSecs % 3600) / 60;
			auto seconds = (std::int32_t)(uptimeSecs % 60);
			length = formatInto(infoBuffer, "Uptime: {}:{:.2}:{:.2}", hours, minutes, seconds);
			SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });

			if (HasAdminRights(rights, AdminRights::Config)) {
				length = formatInto(infoBuffer, "Config Path: \"{}\"", serverConfig.FilePath);
				SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
			}

			if (!serverConfig.Playlist.empty()) {
				length = formatInto(infoBuffer, "Playlist: {}/{}{}",
					(std::uint32_t)(serverConfig.PlaylistIndex + 1), (std::uint32_t)serverConfig.Playlist.size(), serverConfig.RandomizePlaylist ? " (Random)" : "");
				SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
			}
			return true;
		} else if (line == "/players"_s) {
			auto& serverConfig = _networkManager->GetServerConfiguration();
			SendMessage(peer, UI::MessageLevel::Confirm, "List of connected players:"_s);

			StringView playerName;
			char playerNameBuffer[64];
			for (auto& [playerPeer, peerDesc] : _networkManager->GetPeers()) {
				if (!peerDesc->RemotePeer && !peerDesc->Player) {
					continue;
				}

				if (peerDesc->Player) {
					std::size_t length = formatInto(playerNameBuffer, "{}#{}", peerDesc->PlayerName, peerDesc->Player->_playerIndex);
					playerName = { playerNameBuffer, length };
				} else {
					playerName = peerDesc->PlayerName;
				}

				std::size_t length;
				if (_levelState < LevelState::Running) {
					length = formatInto(infoBuffer, "{}.\t{}\t │ {} ms\t │ P: {}\t │ I: {}\f[w:50] s\f[/w]",
						peerDesc->PositionInRound, playerName, _networkManager->GetRoundTripTimeMs(peerDesc->RemotePeer),
						peerDesc->Points, peerDesc->Player ? (std::int32_t)(peerDesc->IdleElapsedFrames * FrameTimer::SecondsPerFrame) : -1);
				} else if (serverConfig.GameMode == MpGameMode::Race || serverConfig.GameMode == MpGameMode::TeamRace) {
					length = formatInto(infoBuffer, "{}.\t{}\t │ {} ms\t │ P: {}\t │ K: {}\t │ D: {}\t │ I: {}\f[w:50] s\f[/w]\t│ Laps: {}/{}",
						peerDesc->PositionInRound, playerName, _networkManager->GetRoundTripTimeMs(peerDesc->RemotePeer),
						peerDesc->Points, peerDesc->Kills, peerDesc->Deaths, peerDesc->Player ? (std::int32_t)(peerDesc->IdleElapsedFrames * FrameTimer::SecondsPerFrame) : -1, 
						peerDesc->Laps + 1, serverConfig.TotalLaps);
				} else if (serverConfig.GameMode == MpGameMode::TreasureHunt || serverConfig.GameMode == MpGameMode::TeamTreasureHunt) {
					length = formatInto(infoBuffer, "{}.\t{}\t │ {} ms\t │ P: {}\t │ K: {}\t │ D: {}\t │ I: {}\f[w:50] s\f[/w]\t│ Treasure: {}",
						peerDesc->PositionInRound, playerName, _networkManager->GetRoundTripTimeMs(peerDesc->RemotePeer),
						peerDesc->Points, peerDesc->Kills, peerDesc->Deaths, peerDesc->Player ? (std::int32_t)(peerDesc->IdleElapsedFrames * FrameTimer::SecondsPerFrame) : -1,
						peerDesc->TreasureCollected);
				} else {
					length = formatInto(infoBuffer, "{}.\t{}\t │ {} ms\t │ P: {}\t │ K: {}\t │ D: {}\t │ I: {}\f[w:50] s\f[/w]",
						peerDesc->PositionInRound, playerName, _networkManager->GetRoundTripTimeMs(peerDesc->RemotePeer),
						peerDesc->Points, peerDesc->Kills, peerDesc->Deaths,
						peerDesc->Player ? (std::int32_t)(peerDesc->IdleElapsedFrames * FrameTimer::SecondsPerFrame) : -1);
				}
				SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
			}
			return true;
		} else if (line.hasPrefix("/set "_s)) {
			auto [variableName, sep, value] = line.exceptPrefix("/set "_s).trimmedPrefix().partition(' ');
			// The rest is only about the running round
			bool isServerOption = (variableName == "welcome"_s || variableName == "name"_s || variableName == "cheats"_s || variableName == "anticheat"_s || variableName == "anticheatkick"_s);
			if (isAllowed(isServerOption ? AdminRights::Config : AdminRights::Rounds)) {
				if (variableName == "mode"_s) {
					MpGameMode gameMode = NetworkManager::StringToGameMode(value.trimmed());
					if (gameMode == MpGameMode::Unknown) {
						return false;
					}

					if (SetGameMode(gameMode)) {
						std::size_t length = formatInto(infoBuffer, "Game mode set to \f[w:80]\f[c:#707070]{}\f[/c]\f[/w]",
							NetworkManager::GameModeToString(gameMode));
						SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
						return true;
					}
				} else if (variableName == "level"_s) {
					String nextLevel = ContentResolver::Get().ResolveLevelName(value.trimmed());
					if (ContentResolver::Get().LevelExists(nextLevel)) {
						LOGD("Changing level to \"{}\"", nextLevel);

						auto& serverConfig = _networkManager->GetServerConfiguration();
						serverConfig.PlaylistIndex = -1;

						LevelInitialization levelInit;
						PrepareNextLevelInitialization(levelInit);
						levelInit.LevelName = Death::move(nextLevel);
						levelInit.LastExitType = ExitType::Normal;
						HandleLevelChange(Death::move(levelInit));
					} else {
						SendMessage(peer, UI::MessageLevel::Confirm, "Level doesn't exist");
					}
					return true;
				} else if (variableName == "welcome"_s) {
					SetWelcomeMessage(StringUtils::replaceAll(value.trimmed(), "\\n"_s, "\n"_s));
					SendMessage(peer, UI::MessageLevel::Confirm, "Lobby message changed");
					return true;
				} else if (variableName == "name"_s) {
					auto& serverConfig = _networkManager->GetServerConfiguration();

					_networkManager->SetServerName(value.trimmed());

					std::size_t length = 0;
					if (!serverConfig.ServerName.empty()) {
						length = formatInto(infoBuffer, "Server name set to \f[w:80]\f[c:#707070]{}\f[/c]\f[/w]", serverConfig.ServerName);
					} else if (!serverConfig.IsPrivate || serverConfig.AllowLocalDiscovery) {
						length = formatInto(infoBuffer, "Server visibility to \f[w:80]\f[c:#707070]hidden\f[/c]\f[/w]");
					}
					SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
					return true;
				} else if (variableName == "spawning"_s) {
					auto boolValue = StringUtils::lowercase(value.trimmed());
					if (boolValue == "false"_s || boolValue == "off"_s || boolValue == "0"_s) {
						_enableSpawning = false;
					} else if (boolValue == "true"_s || boolValue == "on"_s || boolValue == "1"_s) {
						_enableSpawning = true;
					} else {
						return false;
					}

					std::size_t length = formatInto(infoBuffer, "Spawning set to \f[w:80]\f[c:#707070]{}\f[/c]\f[/w]", _enableSpawning ? "Enabled"_s : "Disabled"_s);
					SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
					return true;
				} else if (variableName == "cheats"_s) {
					auto& serverConfig = _networkManager->GetServerConfiguration();

					auto boolValue = StringUtils::lowercase(value.trimmed());
					if (boolValue == "false"_s || boolValue == "off"_s || boolValue == "0"_s) {
						serverConfig.AllowCheats = false;
					} else if (boolValue == "true"_s || boolValue == "on"_s || boolValue == "1"_s) {
						serverConfig.AllowCheats = true;
					} else {
						return false;
					}

					std::size_t length = formatInto(infoBuffer, "Cheats set to \f[w:80]\f[c:#707070]{}\f[/c]\f[/w]", serverConfig.AllowCheats ? "Enabled"_s : "Disabled"_s);
					SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
					return true;
				} else if (variableName == "anticheat"_s) {
					auto& serverConfig = _networkManager->GetServerConfiguration();

					auto modeValue = StringUtils::lowercase(value.trimmed());
					if (modeValue == "false"_s || modeValue == "off"_s || modeValue == "0"_s) {
						serverConfig.AntiCheat = AntiCheatMode::Disabled;
					} else if (modeValue == "true"_s || modeValue == "on"_s || modeValue == "basic"_s || modeValue == "1"_s) {
						serverConfig.AntiCheat = AntiCheatMode::Basic;
					} else if (modeValue == "balanced"_s || modeValue == "2"_s) {
						serverConfig.AntiCheat = AntiCheatMode::Balanced;
					} else if (modeValue == "strict"_s || modeValue == "3"_s) {
						serverConfig.AntiCheat = AntiCheatMode::Strict;
					} else {
						return false;
					}

					StringView modeName;
					switch (serverConfig.AntiCheat) {
						default:
						case AntiCheatMode::Disabled: modeName = "Disabled"_s; break;
						case AntiCheatMode::Basic: modeName = "Basic"_s; break;
						case AntiCheatMode::Balanced: modeName = "Balanced"_s; break;
						case AntiCheatMode::Strict: modeName = "Strict"_s; break;
					}

					std::size_t length = formatInto(infoBuffer, "Anti-cheat set to \f[w:80]\f[c:#707070]{}\f[/c]\f[/w]", modeName);
					SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
					return true;
				} else if (variableName == "anticheatkick"_s) {
					auto& serverConfig = _networkManager->GetServerConfiguration();

					auto boolValue = StringUtils::lowercase(value.trimmed());
					if (boolValue == "false"_s || boolValue == "off"_s || boolValue == "0"_s) {
						serverConfig.AntiCheatKick = false;
					} else if (boolValue == "true"_s || boolValue == "on"_s || boolValue == "1"_s) {
						serverConfig.AntiCheatKick = true;
					} else {
						return false;
					}

					std::size_t length = formatInto(infoBuffer, "Anti-cheat kicking set to \f[w:80]\f[c:#707070]{}\f[/c]\f[/w]", serverConfig.AntiCheatKick ? "Enabled"_s : "Disabled"_s);
					SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
					return true;
				} else if (variableName == "kills"_s) {
					value = value.trimmed();
					auto intValue = stou32(value.data(), value.size());
					if (intValue <= 0 || intValue > INT32_MAX) {
						SendMessage(peer, UI::MessageLevel::Confirm, "Value out of range"_s);
						return true;
					}

					auto& serverConfig = _networkManager->GetServerConfiguration();

					serverConfig.TotalKills = intValue;
					SynchronizeGameMode();
					SendMessage(peer, UI::MessageLevel::Confirm, "Value changed successfully"_s);
					return true;
				} else if (variableName == "laps"_s) {
					value = value.trimmed();
					auto intValue = stou32(value.data(), value.size());
					if (intValue <= 0 || intValue > INT32_MAX) {
						SendMessage(peer, UI::MessageLevel::Confirm, "Value out of range"_s);
						return true;
					}

					auto& serverConfig = _networkManager->GetServerConfiguration();

					serverConfig.TotalLaps = intValue;
					SynchronizeGameMode();
					SendMessage(peer, UI::MessageLevel::Confirm, "Value changed successfully"_s);
					return true;
				} else if (variableName == "treasure"_s) {
					value = value.trimmed();
					auto intValue = stou32(value.data(), value.size());
					if (intValue > INT32_MAX) {
						SendMessage(peer, UI::MessageLevel::Confirm, "Value out of range"_s);
						return true;
					}

					auto& serverConfig = _networkManager->GetServerConfiguration();

					serverConfig.TotalTreasureCollected = intValue;
					_autoWeightTreasure = (serverConfig.TotalTreasureCollected == 0);
					SynchronizeGameMode();
					SendMessage(peer, UI::MessageLevel::Confirm, "Value changed successfully"_s);
					return true;
				} else if (variableName == "teamcount"_s) {
					value = value.trimmed();
					auto intValue = stou32(value.data(), value.size());
					if (intValue < 2 || intValue > MaxTeamCount) {
						SendMessage(peer, UI::MessageLevel::Confirm, ServerMessage(ServerMessageType::TeamCountOutOfRange, (std::int32_t)MaxTeamCount));
						return true;
					}

					auto& serverConfig = _networkManager->GetServerConfiguration();
					serverConfig.TeamCount = (std::uint8_t)intValue;

					// Changing the team count requires re-splitting the teams, which restarts the round
					SetGameMode(serverConfig.GameMode);
					SendMessage(peer, UI::MessageLevel::Confirm, "Value changed successfully"_s);
					return true;
				} else if (variableName == "autobalance"_s) {
					auto boolValue = StringUtils::lowercase(value.trimmed());
					auto& serverConfig = _networkManager->GetServerConfiguration();
					if (boolValue == "false"_s || boolValue == "off"_s || boolValue == "0"_s) {
						serverConfig.AutoBalanceTeams = false;
					} else if (boolValue == "true"_s || boolValue == "on"_s || boolValue == "1"_s) {
						serverConfig.AutoBalanceTeams = true;
					} else {
						return false;
					}

					SynchronizeGameMode();
					if (serverConfig.AutoBalanceTeams) {
						RebalanceTeams(false);
					}
					std::size_t length = formatInto(infoBuffer, "Auto-balance set to \f[w:80]\f[c:#707070]{}\f[/c]\f[/w]", serverConfig.AutoBalanceTeams ? "Enabled"_s : "Disabled"_s);
					SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
					return true;
				} else if (variableName == "friendlyfire"_s) {
					auto boolValue = StringUtils::lowercase(value.trimmed());
					auto& serverConfig = _networkManager->GetServerConfiguration();
					if (boolValue == "false"_s || boolValue == "off"_s || boolValue == "0"_s) {
						serverConfig.FriendlyFire = false;
					} else if (boolValue == "true"_s || boolValue == "on"_s || boolValue == "1"_s) {
						serverConfig.FriendlyFire = true;
					} else {
						return false;
					}

					SynchronizeGameMode();
					std::size_t length = formatInto(infoBuffer, "Friendly fire set to \f[w:80]\f[c:#707070]{}\f[/c]\f[/w]", serverConfig.FriendlyFire ? "Enabled"_s : "Disabled"_s);
					SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
					return true;
				} else if (variableName == "teamselect"_s) {
					auto boolValue = StringUtils::lowercase(value.trimmed());
					auto& serverConfig = _networkManager->GetServerConfiguration();
					if (boolValue == "false"_s || boolValue == "off"_s || boolValue == "0"_s) {
						serverConfig.AllowTeamSelection = false;
					} else if (boolValue == "true"_s || boolValue == "on"_s || boolValue == "1"_s) {
						serverConfig.AllowTeamSelection = true;
					} else {
						return false;
					}

					SynchronizeGameMode();
					std::size_t length = formatInto(infoBuffer, "Team selection set to \f[w:80]\f[c:#707070]{}\f[/c]\f[/w]", serverConfig.AllowTeamSelection ? "Enabled"_s : "Disabled"_s);
					SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
					return true;
				} else if (variableName == "extendedview"_s) {
					auto boolValue = StringUtils::lowercase(value.trimmed());
					auto& serverConfig = _networkManager->GetServerConfiguration();
					if (boolValue == "false"_s || boolValue == "off"_s || boolValue == "0"_s) {
						serverConfig.AllowExtendedView = false;
						serverConfig.AllowExtendedViewSet = true;
					} else if (boolValue == "true"_s || boolValue == "on"_s || boolValue == "1"_s) {
						serverConfig.AllowExtendedView = true;
						serverConfig.AllowExtendedViewSet = true;
					} else if (boolValue == "default"_s) {
						serverConfig.AllowExtendedViewSet = false;
					} else {
						return false;
					}

					SynchronizeGameMode();
					std::size_t length = formatInto(infoBuffer, "Extended view set to \f[w:80]\f[c:#707070]{}\f[/c]\f[/w]", IsExtendedViewAllowed() ? "Enabled"_s : "Disabled"_s);
					SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
					return true;
				}
			}
		} else if (line.hasPrefix("/team "_s)) {
			// Any player can request to change their own team (subject to AllowTeamSelection and balancing)
			auto arg = StringUtils::lowercase(line.exceptPrefix("/team "_s).trimmed());
			std::uint8_t requestedTeam;
			if (arg == "blue"_s || arg == "0"_s) {
				requestedTeam = 0;
			} else if (arg == "red"_s || arg == "1"_s) {
				requestedTeam = 1;
			} else if (arg == "green"_s || arg == "2"_s) {
				requestedTeam = 2;
			} else if (arg == "yellow"_s || arg == "3"_s) {
				requestedTeam = 3;
			} else if (arg == "auto"_s) {
				requestedTeam = NoPreferredTeam;
			} else {
				SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::TeamUsage));
				return true;
			}

			if (peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				if (peerDesc != nullptr && peerDesc->Player != nullptr && ChangePlayerTeam(peerDesc->Player, requestedTeam, false)) {
					SendMessage(peer, UI::MessageLevel::Info, ServerMessage(ServerMessageType::TeamJoined, ServerMessageTeam{peerDesc->Team}));
				} else {
					SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::CannotChangeTeam));
				}
			} else {
				// Host console
				RequestChangeTeam(requestedTeam);
			}
			return true;
		} else if (line == "/balance"_s) {
			if (isAllowed(AdminRights::Players)) {
				auto& serverConfig = _networkManager->GetServerConfiguration();
				if (!IsTeamGameMode(serverConfig.GameMode)) {
					SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::TeamsOnlyInTeamModes));
				} else {
					RebalanceTeams(true);
					SendMessage(peer, UI::MessageLevel::Confirm, ServerMessage(ServerMessageType::TeamsRebalancedReply));
				}
			}
			return true;
		} else if (line.hasPrefix("/setteam "_s)) {
			if (isAllowed(AdminRights::Players)) {
				auto [playerArg, sep, teamArg] = line.exceptPrefix("/setteam "_s).trimmedPrefix().partition(' ');
				auto& serverConfig = _networkManager->GetServerConfiguration();
				if (!IsTeamGameMode(serverConfig.GameMode)) {
					SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::TeamsOnlyInTeamModes));
					return true;
				}

				auto teamStr = StringUtils::lowercase(teamArg.trimmed());
				std::uint8_t team;
				if (teamStr == "blue"_s || teamStr == "0"_s) {
					team = 0;
				} else if (teamStr == "red"_s || teamStr == "1"_s) {
					team = 1;
				} else if (teamStr == "green"_s || teamStr == "2"_s) {
					team = 2;
				} else if (teamStr == "yellow"_s || teamStr == "3"_s) {
					team = 3;
				} else {
					SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::SetTeamUsage));
					return true;
				}

				// Only a number is taken as the number of the player too
				String playerStr = playerArg.trimmed();
				if (!playerStr.empty() && std::all_of(playerStr.begin(), playerStr.end(), [](char c) { return (c >= '0' && c <= '9'); })) {
					playerStr = "#"_s + playerStr;
				}
				auto targetDesc = findPlayer(playerStr);
				if (targetDesc == nullptr || !canActAgainst(*targetDesc)) {
					return true;
				}
				MpPlayer* target = targetDesc->Player;
				if (target != nullptr && ChangePlayerTeam(target, team, true)) {
					SendMessage(peer, UI::MessageLevel::Confirm, ServerMessage(ServerMessageType::PlayerMovedToTeam, std::uint32_t(target->_playerIndex), ServerMessageTeam{team}));
				} else {
					SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::PlayerNotFound));
				}
			}
			return true;
		} else if (line == "/refresh"_s) {
			if (isAllowed(AdminRights::Config)) {
				auto& serverConfig = _networkManager->GetServerConfiguration();
				auto prevGameMode = serverConfig.GameMode;
				auto prevTeamCount = serverConfig.TeamCount;

				auto result = _networkManager->RefreshServerConfiguration();
				if (result == NetworkManager::RefreshResult::Failed) {
					SendMessage(peer, UI::MessageLevel::Error, "Server configuration cannot be reloaded, the reason is in the log"_s);
					return true;
				}

				// Refresh all affected properties
				OnConfigurationChanged();

				// Nothing starts again if the round stays as it was, and cooperation goes on in the same level of the episode
				bool isStillCooperation = (serverConfig.GameMode == MpGameMode::Cooperation && prevGameMode == MpGameMode::Cooperation);
				if (result == NetworkManager::RefreshResult::RoundRemoved) {
					if (SelectNextInPlaylist()) {
						ApplyFromPlaylist();
					}
				} else if (result == NetworkManager::RefreshResult::RoundChanged && !isStillCooperation && IsPlaylistUsed()) {
					ApplyFromPlaylist();
				} else if (serverConfig.GameMode != prevGameMode || serverConfig.TeamCount != prevTeamCount) {
					SetGameMode(serverConfig.GameMode);
				}
				SendMessage(peer, UI::MessageLevel::Info, "Server configuration reloaded"_s);
			}
			return true;
		} else if (line == "/reset points"_s) {
			if (isAllowed(AdminRights::Rounds)) {
				ResetPeerPoints();
				SendMessage(peer, UI::MessageLevel::Confirm, "All points reset"_s);
			}
			return true;
		} else if (line.hasPrefix("/alert "_s)) {
			if (isAllowed(AdminRights::Players)) {
				StringView message = line.exceptPrefix("/alert "_s).trimmed();
				ShowAlertToAllPlayers(message);
			}
			return true;
		} else if (line == "/skip"_s) {
			if (isAllowed(AdminRights::Rounds)) {
				SkipCountdown();
			}
			return true;
		} else if (line == "/next"_s) {
			if (isAllowed(AdminRights::Rounds)) {
				if (!StartNextRound()) {
					SendMessage(peer, UI::MessageLevel::Confirm, "No next level is defined for this level");
				}
			}
			return true;
		} else if (line == "/mutators"_s || line.hasPrefix("/mutators "_s)) {
			if (isAllowed(AdminRights::Rounds)) {
				ProcessMutatorsCommand(peer, line.exceptPrefix(9).trimmed());
			}
			return true;
		} else if (line == "/playlist"_s || line.hasPrefix("/playlist "_s)) {
			if (isAllowed(AdminRights::Rounds)) {
				auto& serverConfig = _networkManager->GetServerConfiguration();
				StringView value = line.exceptPrefix(9).trimmed();
				if (value == "list"_s || value.hasPrefix("save "_s) || value.hasPrefix("load "_s)) {
					if (isAllowed(AdminRights::Config)) {
						ProcessPlaylistCommand(peer, value);
					}
				} else if (!value.empty()) {
					bool isNumber = std::all_of(value.begin(), value.end(), [](char c) { return (c >= '0' && c <= '9'); });
					std::uint32_t idx = (isNumber && value.size() < 10 ? stou32(value.data(), value.size()) : UINT32_MAX);
					std::int32_t prevIndex = serverConfig.PlaylistIndex;
					if (!isNumber) {
						SendMessage(peer, UI::MessageLevel::Error, "Usage: /playlist [<index from 0>], /playlist list, /playlist save <name>, /playlist load <name>"_s);
					} else if (idx >= serverConfig.Playlist.size()) {
						SendMessage(peer, UI::MessageLevel::Error, format("The playlist has only {} rounds, they're counted from 0", serverConfig.Playlist.size()));
					} else {
						serverConfig.PlaylistIndex = std::int32_t(idx);
						if (!ApplyFromPlaylist()) {
							serverConfig.PlaylistIndex = prevIndex;
							SendMessage(peer, UI::MessageLevel::Error, "The level of this round doesn't exist"_s);
						}
					}
				} else if (!SkipInPlaylist()) {
					SendMessage(peer, UI::MessageLevel::Error, "There's no other round in the playlist"_s);
				}
			}
			return true;
		} else if (line == "/admin"_s || line.hasPrefix("/admin "_s)) {
			if (isAllowed(AdminRights::All)) {
				ProcessAdminCommand(peer, line.exceptPrefix(6).trimmed());
			}
			return true;
		} else if (line == "/focus"_s || line.hasPrefix("/focus "_s)) {
			if (isAllowed(AdminRights::Players)) {
				ProcessSpectateFocusCommand(peer, line.exceptPrefix(6).trimmed());
			}
			return true;
		} else if (line.hasPrefix("/ip "_s)) {
			if (isAllowed(AdminRights::Bans)) {
				if (auto peerDesc = findPlayer(line.exceptPrefix("/ip "_s).trimmed())) {
					std::size_t length;
					if (peerDesc->RemotePeer) {
						length = formatInto(infoBuffer, "{} ({}) is connected from {}", peerDesc->PlayerName,
							NetworkManager::UuidToString(peerDesc->UniquePlayerID), _networkManager->AddressToString(peerDesc->RemotePeer));
					} else {
						length = formatInto(infoBuffer, "{} is connected locally", peerDesc->PlayerName);
					}
					SendMessage(peer, UI::MessageLevel::Confirm, { infoBuffer, length });
				}
			}
			return true;
		} else if (line.hasPrefix("/kick "_s)) {
			if (isAllowed(AdminRights::Players)) {
				auto peerDesc = findPlayer(line.exceptPrefix("/kick "_s).trimmed());
				if (peerDesc != nullptr && peerDesc->RemotePeer && canActAgainst(*peerDesc)) {
					_networkManager->Kick(peerDesc->RemotePeer, Reason::Kicked);
				}
			}
			return true;
		} else if (line == "/kill"_s) {
			auto peerDesc = (peer ? _networkManager->GetPeerDescriptor(peer) : _networkManager->GetPeerDescriptor(LocalPeer));
			if (peerDesc != nullptr && peerDesc->Player != nullptr) {
				peerDesc->Player->TakeDamage(INT32_MAX, 0.0f, true);
			}
			return true;
		} else if (line.hasPrefix("/kill "_s)) {
			if (isAllowed(AdminRights::Players)) {
				auto peerDesc = findPlayer(line.exceptPrefix("/kill "_s).trimmed());
				if (peerDesc != nullptr && canActAgainst(*peerDesc)) {
					KillPlayer(*peerDesc);
				}
			}
			return true;
		} else if (line.hasPrefix("/vote "_s)) {
			if (_activePoll != VoteType::None) {
				if (HasAdminRights(rights, AdminRights::Rounds) && line == "/vote cancel"_s) {
					CancelPoll();
					return true;
				} else {
					SendMessage(peer, UI::MessageLevel::Error, ServerMessage(ServerMessageType::PollAlreadyActive,
						(std::int32_t)(_activePollTimeLeft * FrameTimer::SecondsPerFrame)));
					return true;
				}
			}

			if (auto typeStr = line.exceptPrefix("/vote "_s)) {
				VoteType type;
				if (typeStr == "restart"_s) {
					// TODO: Support also non-playlist mode
					type = VoteType::Restart;
					SendMessageToAllPlayers(ServerMessage(ServerMessageType::PollStartedRestart));
				} else if (typeStr == "reset points"_s) {
					type = VoteType::ResetPoints;
					SendMessageToAllPlayers(ServerMessage(ServerMessageType::PollStartedResetPoints));
				} else if (typeStr == "skip"_s) {
					// TODO: Support also non-playlist mode
					type = VoteType::Skip;
					SendMessageToAllPlayers(ServerMessage(ServerMessageType::PollStartedSkip));
				} else if (typeStr == "kick"_s) {
					// TODO: Allow to vote kick for a specific player
					//type = VoteType::Kick;
					//formatString(infoBuffer, "Poll started to \f[c:#777777]kick player ...\f[/c], type \f[c:#608050]/yes\f[/c] to vote", typeStr.data());
					//SendServerMessageToAll(infoBuffer);
					return true;
				} else {
					SendMessage(peer, UI::MessageLevel::Error, ServerMessage(ServerMessageType::PollUnsupportedType, typeStr));
					return true;
				}

				_activePoll = type;
				_activePollTimeLeft = 60.0f * FrameTimer::FramesPerSecond;

				for (auto& [playerPeer, peerDesc] : _networkManager->GetPeers()) {
					peerDesc->VotedYes = (playerPeer == peer);
				}
				return true;
			} else {
				return false;
			}
		} else if (line == "/yes"_s) {
			if (_activePoll != VoteType::None) {
				auto peerDesc = (peer ? _networkManager->GetPeerDescriptor(peer) : _networkManager->GetPeerDescriptor(LocalPeer));
				if (peerDesc != nullptr) {
					if (!peerDesc->VotedYes) {
						peerDesc->VotedYes = true;
						SendMessage(peer, UI::MessageLevel::Confirm, ServerMessage(ServerMessageType::PollVoted));
					} else {
						SendMessage(peer, UI::MessageLevel::Confirm, ServerMessage(ServerMessageType::PollAlreadyVoted));
					}
				}
			} else {
				SendMessage(peer, UI::MessageLevel::Error, ServerMessage(ServerMessageType::PollNotActive));
			}
			return true;
		}

		return false;
	}

	void MpLevelHandler::SendMessage(const Peer& peer, UI::MessageLevel level, StringView message)
	{
		if (!peer.IsValid()) {
			if (ContentResolver::Get().IsHeadless()) {
#if defined(DEATH_TRACE)
				switch (level) {
					default: __DEATH_TRACE(TraceLevel::Info, {}, "< │ {}", message); break;
					case UI::MessageLevel::Echo: __DEATH_TRACE(TraceLevel::Info, {}, "> │ {}", message); break;
					case UI::MessageLevel::Warning: __DEATH_TRACE(TraceLevel::Warning, {}, "< │ {}", message); break;
					case UI::MessageLevel::Error: __DEATH_TRACE(TraceLevel::Error, {}, "< │ {}", message); break;
					case UI::MessageLevel::Assert: __DEATH_TRACE(TraceLevel::Assert, {}, "< │ {}", message); break;
					case UI::MessageLevel::Fatal: __DEATH_TRACE(TraceLevel::Fatal, {}, "< │ {}", message); break;
				}
#endif
			} else {
				_console->WriteLine(UI::MessageLevel::Info, message);
			}
			return;
		}

		if DEATH_UNLIKELY(_isLocalSession) {
			// Synthetic local peers are never addressable, so the message can only go to the local console
			_console->WriteLine(level, message);
			return;
		}

		SendServerMessage(peer, ServerMessageDisplay::Console, level, ServerMessage(ServerMessageType::Text, message));
	}

	void MpLevelHandler::SendPrivateMessage(const Peer& peer, StringView message)
	{
		if (!peer.IsValid() && ContentResolver::Get().IsHeadless()) {
			// Only to the terminal, the log can go to a file
			std::fwrite(message.data(), 1, message.size(), stdout);
			std::fputc('\n', stdout);
			std::fflush(stdout);
			return;
		}

		// Neither the server nor the client writes this level to the log
		SendMessage(peer, UI::MessageLevel::Info, message);
	}

	void MpLevelHandler::ProcessAdminCommand(const Peer& peer, StringView args)
	{
		auto* administration = _networkManager->GetAdministration();
		if (administration == nullptr) {
			return;
		}

		auto describeRights = [](AdminRights rights) -> String {
			return (rights == AdminRights::All ? String("all rights"_s) : rights == AdminRights::None ? String("no rights"_s) : AdminRightsToString(rights));
		};
		const auto& serverConfig = _networkManager->GetServerConfiguration();

		if (args.empty()) {
#if defined(WITH_ADMIN_PANEL)
			if (!peer && CanOpenAdministration() && !ContentResolver::Get().IsHeadless()) {
				OpenAdministration();
				return;
			}
#endif
			SendMessage(peer, UI::MessageLevel::Confirm, "The host is always an admin, see also /admin list"_s);
			return;
		}
		if (args == "list"_s) {
			auto peers = _networkManager->GetPeers();
			SendMessage(peer, UI::MessageLevel::Confirm, format("{} admin groups", std::uint32_t(serverConfig.AdminGroups.size())));
			for (const AdminGroup& group : serverConfig.AdminGroups) {
				String members;
				for (auto& [otherPeer, otherPeerDesc] : peers) {
					if (otherPeerDesc->RemotePeer && otherPeerDesc->HasAdminKey && group.HasKey &&
						std::memcmp(otherPeerDesc->AdminKey.data(), group.Key.data(), group.Key.size()) == 0) {
						members = String(members + (members.empty() ? " - logged in: "_s : ", "_s) + otherPeerDesc->PlayerName);
					}
				}
				SendMessage(peer, UI::MessageLevel::Confirm, format("{} - {}{}{}", group.Name, describeRights(group.Rights),
					group.HasKey ? ""_s : " - without a password"_s, members));
			}
			SendMessage(peer, UI::MessageLevel::Confirm, format("{} admins listed by ID", std::uint32_t(serverConfig.AdminUniquePlayerIDs.size())));
			for (const auto& [adminId, adminRights] : serverConfig.AdminUniquePlayerIDs) {
				String playerName;
				for (auto& [otherPeer, otherPeerDesc] : peers) {
					if (otherPeerDesc->RemotePeer && NetworkManager::UuidToString(otherPeerDesc->UniquePlayerID) == adminId) {
						playerName = String(" - connected as "_s + otherPeerDesc->PlayerName);
						break;
					}
				}
				SendMessage(peer, UI::MessageLevel::Confirm, format("{} - {}{}", adminId,
					adminRights.empty() || adminRights == "*"_s ? "all rights"_s : StringView(adminRights), playerName));
			}
			return;
		}

		if (args.hasPrefix("group "_s)) {
			auto actionParts = args.exceptPrefix("group "_s).trimmedPrefix().partition(' ');
			auto nameParts = actionParts[2].trimmed().partition(' ');
			StringView action = actionParts[0];
			StringView name = nameParts[0];
			StringView rightsList = nameParts[2].trimmed();

			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			if (peer && peerDesc == nullptr) {
				return;
			}
			AdminActor actor = (peerDesc != nullptr ? ServerAdministration::GetActor(*peerDesc) : AdminActor{ "Server"_s, AdminRights::All, {} });
			AdminGroupResult result;
			String password;
			if (action == "add"_s && !name.empty()) {
				AdminRights rights = AdminRights::Players;
				if (!rightsList.empty() && !TryParseAdminRights(rightsList, rights)) {
					SendMessage(peer, UI::MessageLevel::Error, "Rights are spectate, view-players, players, bans, rounds, view-config, config, packs, or * for all of them"_s);
					return;
				}
				result = administration->AddGroup(name, rights, password);
				if (result == AdminGroupResult::Success) {
					SendMessage(peer, UI::MessageLevel::Confirm, format("Admin group \"{}\" was added with {}", name, describeRights(rights)));
				}
			} else if (action == "password"_s && !name.empty()) {
				name = actionParts[2].trimmed();
				result = administration->ResetGroupPassword(actor, name, password);
			} else if (action == "remove"_s && !name.empty()) {
				name = actionParts[2].trimmed();
				result = administration->RemoveGroup(actor, name);
				if (result == AdminGroupResult::Success) {
					SendMessage(peer, UI::MessageLevel::Confirm, format("Admin group \"{}\" was removed", name));
				}
			} else {
				SendMessage(peer, UI::MessageLevel::Error, "Usage: /admin group add <name> [<rights>], /admin group password <name>, /admin group remove <name>"_s);
				return;
			}

			switch (result) {
				case AdminGroupResult::Success: {
					// Writing the file takes a while, somebody else could get the same peer meanwhile
					if (!password.empty() && _networkManager->GetPeerDescriptor(peer) == peerDesc) {
						SendPrivateMessage(peer, format("New password of admin group \"{}\", it won't be shown again: {}", name, password));
					}
					break;
				}
				case AdminGroupResult::InvalidName: SendMessage(peer, UI::MessageLevel::Error, "This name can't be used for an admin group"_s); break;
				case AdminGroupResult::AlreadyExists: SendMessage(peer, UI::MessageLevel::Error, "There's already an admin group with this name"_s); break;
				case AdminGroupResult::NotFound: SendMessage(peer, UI::MessageLevel::Error, "There's no admin group with this name"_s); break;
				case AdminGroupResult::NotSaved: SendMessage(peer, UI::MessageLevel::Error, "The configuration file can't be changed, the reason is in the log"_s); break;
				case AdminGroupResult::Unavailable: SendMessage(peer, UI::MessageLevel::Error, "A password can't be created on this device"_s); break;
				case AdminGroupResult::Yourself: SendMessage(peer, UI::MessageLevel::Error, "You have your own rights from this group"_s); break;
			}
			return;
		}

		SendMessage(peer, UI::MessageLevel::Error, "Usage: /admin list, /admin group <add/password/remove> <name>"_s);
	}

	bool MpLevelHandler::ProcessLocalAdminCommand(StringView args)
	{
		if (args == "list"_s || args == "group"_s || args.hasPrefix("group "_s)) {
			return false;
		}

		auto peerDesc = _networkManager->GetPeerDescriptor(LocalPeer);
		if (args.empty()) {
#if defined(WITH_ADMIN_PANEL)
			if (CanOpenAdministration()) {
				OpenAdministration();
				return true;
			}
#endif
			if (peerDesc != nullptr && peerDesc->Rights != AdminRights::None) {
				// TRANSLATORS: Reply in the console to the /admin command, {} is a list of rights that isn't translated, or * for all of them, keep /admin logout as it is
				_console->WriteLine(UI::MessageLevel::Info, _f("You are an admin of this server with rights \"{}\", type /admin logout to log out", AdminRightsToString(peerDesc->Rights)));
			} else {
				// The ID of the player can be enough, the server asks for a password otherwise
				_networkManager->LoginAsAdmin({});
			}
		} else if (args == "logout"_s) {
			if (peerDesc != nullptr && peerDesc->Rights != AdminRights::None) {
				_networkManager->LogoutAsAdmin();
			} else {
				// TRANSLATORS: Reply in the console to the /admin logout command
				_console->WriteLine(UI::MessageLevel::Info, _("You aren't an admin of this server"));
			}
		} else {
			// It could be a password, so it's neither shown nor sent
			// TRANSLATORS: Reply in the console if a player typed something after the /admin command, keep /admin as it is
			_console->WriteLine(UI::MessageLevel::Info, _("Type only /admin, you'll be asked for the password then"));
		}
		return true;
	}

	void MpLevelHandler::OnAdminStatusChanged(AdminLoginResult result)
	{
		auto peerDesc = _networkManager->GetPeerDescriptor(LocalPeer);
		bool hasRights = (peerDesc != nullptr && peerDesc->Rights != AdminRights::None);

		switch (result) {
			case AdminLoginResult::LoggedIn: {
				// TRANSLATORS: Message in the console after a successful login, {} is a list of rights that isn't translated, or * for all of them
				_console->WriteLine(UI::MessageLevel::Info, _f("You are an admin of this server now, your rights are \"{}\"", AdminRightsToString(peerDesc->Rights)));
#if defined(WITH_ADMIN_PANEL)
				if (_console->IsVisible()) {
					// The password was typed there right now, so the player is waiting for it
					OpenAdministration();
				}
#endif
				break;
			}
			case AdminLoginResult::LoggedOut: {
				// TRANSLATORS: Message in the console after the /admin logout command, keep /admin as it is
				_console->WriteLine(UI::MessageLevel::Info, _("You aren't an admin of this server anymore, type /admin to log in again"));
				break;
			}
			case AdminLoginResult::NotAdmin: {
				if (_console->IsVisible()) {
					// TRANSLATORS: Message in the console before a password is typed
					_console->WriteLine(UI::MessageLevel::Info, _("Type the admin password and press Enter, only stars are shown instead of it"));
					_console->AskPassword([this](StringView password) {
						if (!_networkManager->LoginAsAdmin(password)) {
							// TRANSLATORS: Message in the console if the password is too long or there isn't enough memory
							_console->WriteLine(UI::MessageLevel::Error, _("This password can't be used"));
						}
					});
				}
				break;
			}
			case AdminLoginResult::InvalidPassword: {
				if (!ShowConnectionNotices()) {
					// TRANSLATORS: Message in the console after a wrong password of an admin was typed
					_console->WriteLine(UI::MessageLevel::Error, _("Invalid admin password"));
				}
				break;
			}
			case AdminLoginResult::TooManyAttempts: {
				// TRANSLATORS: Message in the console if a password of an admin was typed too many times
				_console->WriteLine(UI::MessageLevel::Error, _("Too many attempts to log in, try it again in a minute"));
				break;
			}
			default: {
				if (hasRights) {
					// TRANSLATORS: Message in the console if somebody changed rights of the player, {} is a list of rights that isn't translated, or * for all of them
					_console->WriteLine(UI::MessageLevel::Info, _f("Your admin rights were changed to \"{}\"", AdminRightsToString(peerDesc->Rights)));
				} else {
					// TRANSLATORS: Message in the console if somebody took all admin rights from the player
					_console->WriteLine(UI::MessageLevel::Info, _("Your admin rights were removed"));
				}
				break;
			}
		}
	}

	void MpLevelHandler::ProcessMutatorsCommand(const Peer& peer, StringView args)
	{
		auto parts = args.partition(' ');
		StringView command = parts[0];
		SmallVector<String, 0> mutators;
		MutatorCatalog::Combine({}, _networkManager->GetServerConfiguration().Mutators, mutators);

		if (command.empty() || command == "list"_s) {
			SmallVector<AdminMutator, 0> known;
			MutatorCatalog::GetAll(known);
			if (mutators.empty()) {
				SendMessage(peer, UI::MessageLevel::Confirm, "No mutators are running"_s);
			} else {
				SendMessage(peer, UI::MessageLevel::Confirm, "List of running mutators:"_s);
				for (const String& name : mutators) {
					SendMessage(peer, UI::MessageLevel::Confirm, format(" - {}", name));
				}
			}
			SendMessage(peer, UI::MessageLevel::Confirm, format("The server has {} mutators{}", known.size(), command.empty() ? ", use \"/mutators list\" to show them"_s : ":"_s));
			for (std::size_t i = 0; i < known.size() && !command.empty(); i++) {
				SendMessage(peer, UI::MessageLevel::Confirm, format(" - {}{}{}", known[i].Name, known[i].Title.empty() ? ""_s : " - "_s, NetworkManager::SanitizeText(known[i].Title)));
			}
			return;
		}

		// Changes that wait for the next round already are a part of it
		RoundOptions round = _networkManager->GetServerConfiguration();
		if (const RoundOptions* waitingRound = _networkManager->GetNextRoundOptions()) {
			round = *waitingRound;
			MutatorCatalog::Combine({}, round.Mutators, mutators);
		}

		String name = MutatorCatalog::NormalizeName(parts[2]);
		if ((command != "add"_s && command != "remove"_s) || name.empty() || MutatorCatalog::IsDisabled(name)) {
			SendMessage(peer, UI::MessageLevel::Error, "Usage: /mutators, /mutators list, /mutators add <name>, /mutators remove <name>"_s);
			return;
		}
		String* found = nullptr;
		for (String& mutator : mutators) {
			if (MutatorCatalog::IsSame(mutator, name) || (!name.contains('/') && MutatorCatalog::IsSame(fs::GetFileName(mutator), name))) {
				found = &mutator;
				break;
			}
		}
		if (command == "add"_s) {
			String fullPath, packPath;
			if (found != nullptr) {
				SendMessage(peer, UI::MessageLevel::Error, format("Mutator \"{}\" is running already", *found));
				return;
			}
			if (!MutatorCatalog::TryFind(name, fullPath, packPath)) {
				SendMessage(peer, UI::MessageLevel::Error, format("Mutator \"{}\" was not found", name));
				return;
			}
			mutators.push_back(name);
		} else if (found != nullptr) {
			mutators.erase(found);
		} else {
			SendMessage(peer, UI::MessageLevel::Error, format("Mutator \"{}\" isn't running", name));
			return;
		}

		// Scripts are loaded with a level, so it starts again
		round.Mutators = Death::move(mutators);
		_networkManager->SetNextRoundOptions(round);
		if (RestartRound({})) {
			SendMessage(peer, UI::MessageLevel::Confirm, command == "add"_s ? "The level starts again with the mutator"_s : "The level starts again without the mutator"_s);
		} else {
			SendMessage(peer, UI::MessageLevel::Confirm, "The change will be used in the next level"_s);
		}
	}

	void MpLevelHandler::ProcessPlaylistCommand(const Peer& peer, StringView args)
	{
		if (args == "list"_s) {
			SmallVector<AdminPreset, 0> presets;
			PlaylistPresets::GetAll(presets);
			if (presets.empty()) {
				SendMessage(peer, UI::MessageLevel::Confirm, "No playlists are saved, use \"/playlist save <name>\""_s);
				return;
			}
			SendMessage(peer, UI::MessageLevel::Confirm, "List of saved playlists:"_s);
			for (const AdminPreset& preset : presets) {
				SendMessage(peer, UI::MessageLevel::Confirm, format("{}\t │ {} rounds", preset.Name, preset.EntryCount));
			}
			return;
		}

		bool isLoad = args.hasPrefix("load "_s);
		StringView name = args.exceptPrefix(5).trimmed();
		if (!PlaylistPresets::IsValidName(name)) {
			SendMessage(peer, UI::MessageLevel::Error, "This name can't be used"_s);
			return;
		}
		auto* administration = _networkManager->GetAdministration();
		if (administration == nullptr) {
			return;
		}

		auto peerDesc = (peer ? _networkManager->GetPeerDescriptor(peer) : nullptr);
		if (peer && peerDesc == nullptr) {
			return;
		}
		AdminActor actor = (peerDesc != nullptr ? ServerAdministration::GetActor(*peerDesc) : AdminActor{ "Server"_s, AdminRights::All, {} });
		AdminActionResult result = (isLoad ? administration->LoadPreset(actor, name) : administration->SaveCurrentPlaylist(actor, name));
		switch (result) {
			case AdminActionResult::Success: {
				if (isLoad) {
					SendMessage(peer, UI::MessageLevel::Confirm, format("Playlist \"{}\" was loaded", name));
					RestartPlaylist();
				} else {
					SendMessage(peer, UI::MessageLevel::Confirm, format("Playlist \"{}\" was saved", name));
				}
				break;
			}
			case AdminActionResult::NotFound: SendMessage(peer, UI::MessageLevel::Error, format("There's no playlist \"{}\", use \"/playlist list\"", name)); break;
			case AdminActionResult::AlreadyExists: SendMessage(peer, UI::MessageLevel::Error, format("Playlist \"{}\" already exists", name)); break;
			case AdminActionResult::Invalid: SendMessage(peer, UI::MessageLevel::Error, "The playlist is empty or it can't be read"_s); break;
			default: SendMessage(peer, UI::MessageLevel::Error, "The file can't be written, the reason is in the log"_s); break;
		}
	}

	void MpLevelHandler::ShowDueAnnouncements()
	{
		auto* administration = _networkManager->GetAdministration();
		if (administration == nullptr || administration->GetAnnouncements().GetItems().empty()) {
			return;
		}
		if (_elapsedFrames < 10.0f * FrameTimer::FramesPerSecond) {
			// Players that still load the level would see it only until it's loaded
			for (const auto& [peer, peerDesc] : _networkManager->GetPeers()) {
				if (peerDesc->RemotePeer && peerDesc->IsAuthenticated && peerDesc->LevelState < PeerLevelState::LevelSynchronized) {
					return;
				}
			}
		}

		SmallVector<Announcement, 0> due;
		administration->GetAnnouncements().TakeDue(DateTime::UtcNow(), due);
		if (due.empty() || _networkManager->GetPeerCount() == 0) {
			// Nobody would see it
			return;
		}
		for (const Announcement& announcement : due) {
			ShowAnnouncement(announcement.Message, announcement.IsAlert);
		}
	}

	void MpLevelHandler::ShowAnnouncement(StringView message, bool isAlert)
	{
		String text = StringUtils::replaceAll(message, "{ServerName}"_s, _networkManager->GetServerConfiguration().ServerName);
		text = StringUtils::replaceAll(text, "{PlayerCount}"_s, format("{}", _networkManager->GetPeerCount()));
		if (isAlert) {
			ShowAlertToAllPlayers(text);
		} else {
			SendMessageToAll(text, true);
		}
	}

#if defined(WITH_ADMIN_PANEL)
	bool MpLevelHandler::CanOpenAdministration() const
	{
		return (!_isLocalSession && _networkManager->GetAdminClient()->CanOpenPage(AdminPage::Overview));
	}

	void MpLevelHandler::OpenAdministration()
	{
		if (CanOpenAdministration()) {
			if (_console->IsVisible()) {
				HideConsole();
			}
			_root->OpenAdministration();
		}
	}
#endif

	bool MpLevelHandler::KillPlayer(PeerDescriptor& peerDesc)
	{
		if (peerDesc.Player == nullptr) {
			return false;
		}
		// It doesn't count as a death, nor does it cost a life
		_silentKill = true;
		KillPlayer(peerDesc.Player);
		_silentKill = false;
		return true;
	}

	bool MpLevelHandler::MovePlayerToTeam(PeerDescriptor& peerDesc, std::uint8_t team)
	{
		return (peerDesc.Player != nullptr && team < GetTeamCountForAdmins() && ChangePlayerTeam(peerDesc.Player, team, true));
	}

	bool MpLevelHandler::FocusSpectatorsOn(const PeerDescriptor* peerDesc)
	{
		if (peerDesc == nullptr) {
			if (_spectateFocusActorId != SpectateFreeCamera) {
				SetSpectateFocus(SpectateFreeCamera);
				SendMessageToAllPlayers(ServerMessage(ServerMessageType::SpectateFocusEnded));
			}
			return true;
		}
		if (peerDesc->Player == nullptr || peerDesc->IsSpectating != SpectateMode::None) {
			return false;
		}
		SetSpectateFocus((std::uint32_t)peerDesc->Player->_playerIndex);
		SendMessageToAllPlayers(ServerMessage(ServerMessageType::SpectateFocusStarted, peerDesc->PlayerName));
		return true;
	}

	void MpLevelHandler::SendAdminMessage(const Peer& peer, StringView adminName, StringView message)
	{
		SendMessage(peer, UI::MessageLevel::Chat, ServerMessage(ServerMessageType::PrivateMessage, adminName, message));
	}

	void MpLevelHandler::FillOverview(AdminOverview& overview)
	{
		overview.LevelName = _levelName;
		overview.FrameTimeUs = std::uint32_t(theApplication().GetFrameTimer().GetLastFrameDuration() * 1000000.0f);
		overview.RoundState = std::uint8_t(_levelState);
		overview.RoundSecsLeft = (_gameTimeLeft > 0.0f ? std::uint32_t(_gameTimeLeft * FrameTimer::SecondsPerFrame) : 0);
	}

	void MpLevelHandler::FillPlayer(const PeerDescriptor& peerDesc, AdminPlayer& player)
	{
		player.SuspicionPercent = std::uint32_t(std::clamp(peerDesc.AntiCheat.Suspicion * 100.0f / AntiCheatKickThreshold, 0.0f, 999.0f));
		if (peerDesc.Player == nullptr) {
			player.Flags |= AdminPlayer::LoadingFlag;
			return;
		}
		player.PlayerIndex = (std::uint32_t)peerDesc.Player->_playerIndex;
		player.Character = std::uint8_t(peerDesc.Player->GetPlayerType());
		player.IdleSecs = std::uint32_t(peerDesc.IdleElapsedFrames * FrameTimer::SecondsPerFrame);
		player.Kills = peerDesc.Kills;
		player.Deaths = peerDesc.Deaths;
		player.Health = std::uint32_t(std::max<std::int32_t>(peerDesc.Player->GetHealth(), 0));
		player.MaxHealth = std::uint32_t(std::max<std::int32_t>(peerDesc.Player->GetMaxHealth(), 0));
		if (GetTeamCountForAdmins() != 0) {
			player.Team = peerDesc.Team;
		}
		if (peerDesc.IsSpectating != SpectateMode::None) {
			player.Flags |= AdminPlayer::SpectatorFlag;
		}
	}

	std::uint8_t MpLevelHandler::GetTeamCountForAdmins()
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		return (IsTeamGameMode(serverConfig.GameMode) ? serverConfig.TeamCount : 0);
	}

	void MpLevelHandler::FillRound(AdminRound& round)
	{
		round.LevelName = _levelName;
		round.State = std::uint8_t(_levelState);
		round.SecsLeft = (_gameTimeLeft > 0.0f ? std::uint32_t(_gameTimeLeft * FrameTimer::SecondsPerFrame) : 0);
		round.HasPoll = (_activePoll != VoteType::None);
	}

	void MpLevelHandler::UpdateRoundOptions(const RoundOptions& round)
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();
		bool enablesBalance = (round.AutoBalanceTeams && !serverConfig.AutoBalanceTeams);
		bool changesTreasure = (round.TotalTreasureCollected != serverConfig.TotalTreasureCollected);
		static_cast<RoundOptions&>(serverConfig) = round;
		if (changesTreasure) {
			_autoWeightTreasure = (serverConfig.TotalTreasureCollected == 0);
		}
		SynchronizeGameMode();
		if (enablesBalance) {
			RebalanceTeams(false);
		}
	}

	bool MpLevelHandler::RestartRound(StringView levelName)
	{
		String nextLevel = (levelName.empty() ? _levelName : ContentResolver::Get().ResolveLevelName(levelName));
		if (!levelName.empty() && !ContentResolver::Get().LevelExists(nextLevel)) {
			return false;
		}
		// What was planned before would replace the level right away
		_enqueuedPlaylistChange = false;

		LevelInitialization levelInit;
		PrepareNextLevelInitialization(levelInit);
		levelInit.LevelName = Death::move(nextLevel);
		levelInit.LastExitType = ExitType::Normal;
		HandleLevelChange(Death::move(levelInit));
		return true;
	}

	bool MpLevelHandler::StartNextRound()
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (!serverConfig.Playlist.empty() && serverConfig.PlaylistIndex >= 0) {
			// Playlist is active: advance to the next entry (wraps around)
			return SkipInPlaylist();
		}

		// Otherwise load the level definition's next level, resolved against the current episode. The current round's
		// outcome is intentionally not evaluated.
		String nextLevel = ResolveNextLevelName(_nextLevelType, _nextLevelName);
		if (nextLevel.empty() || !ContentResolver::Get().LevelExists(nextLevel)) {
			return false;
		}
		LOGD("Skipping to next level \"{}\"", nextLevel);
		LevelInitialization levelInit;
		PrepareNextLevelInitialization(levelInit);
		levelInit.LastExitType = ExitType::Normal;
		HandleLevelChange(Death::move(levelInit));
		return true;
	}

	bool MpLevelHandler::SkipCountdown()
	{
		if (_levelState != LevelState::PreGame || _players.size() < _networkManager->GetServerConfiguration().MinPlayerCount) {
			return false;
		}
		_gameTimeLeft = 0.0f;
		return true;
	}

	bool MpLevelHandler::CancelPoll()
	{
		if (_activePoll == VoteType::None) {
			return false;
		}
		_activePoll = VoteType::None;
		SendMessageToAllPlayers(ServerMessage(ServerMessageType::PollCancelled));
		return true;
	}

	bool MpLevelHandler::PlayPlaylistEntry(std::uint32_t fileIndex)
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();
		for (std::size_t i = 0; i < serverConfig.Playlist.size(); i++) {
			if (serverConfig.Playlist[i].FileIndex == fileIndex) {
				if (!ContentResolver::Get().LevelExists(ContentResolver::Get().ResolveLevelName(serverConfig.Playlist[i].LevelName))) {
					return false;
				}
				serverConfig.PlaylistIndex = std::int32_t(i);
				return ApplyFromPlaylist();
			}
		}
		return false;
	}

	void MpLevelHandler::OnConfigurationChanged()
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		SetWelcomeMessage(serverConfig.WelcomeMessage);
		// Zero stands for a target counted from the level, which takes its place then
		_autoWeightTreasure = (serverConfig.TotalTreasureCollected == 0 || (_autoWeightTreasure && serverConfig.TotalTreasureCollected == _autoTreasureTarget));
		SynchronizeGameMode();
	}

	bool MpLevelHandler::ShowConnectionNotices()
	{
		ConnectionNotices notices = _networkManager->TakeConnectionNotices();
		if ((notices & ConnectionNotices::AdminLoginRefused) != ConnectionNotices::None) {
			// TRANSLATORS: Warning in the console if the password of an admin was changed on the server, keep /admin as it is
			_console->WriteLine(UI::MessageLevel::Warning, _("Your saved admin password isn't valid anymore, type /admin to log in again"));
		}
		return (notices != ConnectionNotices::None);
	}

	void MpLevelHandler::SendMessageToAll(StringView message, bool asChatFromServer)
	{
		String prefixedMessage = message;

		if (asChatFromServer) {
			prefixedMessage = "\f[c:#907060]Server:\f[/c] "_s + prefixedMessage;
		}

		if (!_isLocalSession) {
			MemoryStream packetOut(9 + message.size());
			packetOut.WriteVariableUint32(0); // Local player ID
			packetOut.WriteValue<std::uint8_t>((std::uint8_t)UI::MessageLevel::Chat);
			packetOut.WriteVariableUint32((std::uint32_t)prefixedMessage.size());
			packetOut.Write(prefixedMessage.data(), (std::uint32_t)prefixedMessage.size());

			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->IsAuthenticated);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::ChatMessage, packetOut);
		}

		InvokeAsync([this, message = Death::move(prefixedMessage)]() mutable {
			_console->WriteLine(UI::MessageLevel::Info, message);
		});
	}

	bool MpLevelHandler::SendScriptPacket(std::int32_t toClientID, std::uint32_t toModuleID, ArrayView<const std::uint8_t> data)
	{
		if (_isLocalSession || data.size() > MaxScriptPacketSize) {
			return false;
		}

		// The module is at the end only if it isn't the script of the level
		MemoryStream packet(14 + data.size());
		if (!_isServer) {
			packet.WriteVariableUint32((std::uint32_t)data.size());
			packet.Write(data.data(), (std::uint32_t)data.size());
			if (toModuleID != 0) {
				packet.WriteVariableUint32(toModuleID);
			}
			_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::ScriptPacket, packet);
			return true;
		}

		// From the server, client 0
		packet.WriteValueAsLE<std::int32_t>(0);
		packet.WriteVariableUint32((std::uint32_t)data.size());
		packet.Write(data.data(), (std::uint32_t)data.size());
		if (toModuleID != 0) {
			packet.WriteVariableUint32(toModuleID);
		}
		bool targetFound = false;
		_networkManager->SendTo([this, toClientID, toModuleID, data, &packet, &targetFound](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			if (peerDesc == nullptr || !peerDesc->IsAuthenticated) {
				return false;
			}
			if (peerDesc->LevelState < PeerLevelState::LevelLoaded) {
				// The script of the previous level would get it from onLevelLoad() of the next one. An answer to what the
				// client asked for while it loads this one is sent once it's loaded.
				constexpr std::size_t MaxPendingPackets = 256;
				if (toClientID > 0 && std::int64_t(peerDesc->ClientID) == toClientID && peerDesc->LevelState == PeerLevelState::StreamingMissingAssets &&
					_pendingScriptPackets.size() < MaxPendingPackets) {
					Array<std::uint8_t> bytes(NoInit, std::size_t(packet.GetSize()));
					std::memcpy(bytes.data(), packet.GetBuffer(), bytes.size());
					_pendingScriptPackets.emplace_back(peer, Death::move(bytes));
					targetFound = true;
				}
				return false;
			}
			std::int64_t clientID = peerDesc->ClientID;
			if (toClientID > 0 ? clientID != toClientID : (toClientID < 0 && clientID == -std::int64_t(toClientID))) {
				return false;
			}
			targetFound |= (toClientID > 0);
#if defined(WITH_ANGELSCRIPT)
			if (toModuleID == 0) {
				_scripts->AddPacketToSandbox(peerDesc->ClientID, data);
			}
#endif
			return true;
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::ScriptPacket, packet);
		// A packet for one client fails when there's no such client
		return (toClientID <= 0 || targetFound);
	}

	static constexpr std::uint32_t MaxServerMessageTextLength = 1024;

	static void WriteServerMessage(MemoryStream& packet, ServerMessageDisplay display, UI::MessageLevel level, const ServerMessage& message)
	{
		packet.WriteValue<std::uint8_t>((std::uint8_t)display);
		packet.WriteValue<std::uint8_t>((std::uint8_t)level);
		packet.WriteVariableUint32((std::uint32_t)message.Type);
		std::uint8_t argCount = (std::uint8_t)std::min<std::size_t>(message.Args.size(), ServerMessage::MaxArgs);
		packet.WriteValue<std::uint8_t>(argCount);
		for (std::uint8_t i = 0; i < argCount; i++) {
			const auto& arg = message.Args[i];
			packet.WriteValue<std::uint8_t>((std::uint8_t)arg.Type);
			switch (arg.Type) {
				case ServerMessageArgType::Text: {
					std::uint32_t length = (std::uint32_t)std::min<std::size_t>(arg.Text.size(), MaxServerMessageTextLength);
					packet.WriteVariableUint32(length);
					packet.Write(arg.Text.data(), length);
					break;
				}
				case ServerMessageArgType::Number: {
					packet.WriteVariableInt32(arg.Number);
					break;
				}
				case ServerMessageArgType::Team: {
					packet.WriteValue<std::uint8_t>((std::uint8_t)arg.Number);
					break;
				}
			}
		}
	}

	static bool ReadServerMessage(MemoryStream& packet, ServerMessageDisplay& display, UI::MessageLevel& level, ServerMessage& message)
	{
		display = (ServerMessageDisplay)packet.ReadValue<std::uint8_t>();
		level = (UI::MessageLevel)packet.ReadValue<std::uint8_t>();
		message.Type = (ServerMessageType)packet.ReadVariableUint32();
		std::uint8_t argCount = packet.ReadValue<std::uint8_t>();
		if (argCount > ServerMessage::MaxArgs) {
			return false;
		}
		for (std::uint8_t i = 0; i < argCount; i++) {
			ServerMessageArgType type = (ServerMessageArgType)packet.ReadValue<std::uint8_t>();
			switch (type) {
				case ServerMessageArgType::Text: {
					std::uint32_t length = packet.ReadVariableUint32();
					if (length > MaxServerMessageTextLength) {
						return false;
					}
					String text{NoInit, length};
					if (packet.Read(text.data(), length) != length) {
						return false;
					}
					message.Args.emplace_back(text);
					break;
				}
				case ServerMessageArgType::Number: {
					message.Args.emplace_back(packet.ReadVariableInt32());
					break;
				}
				case ServerMessageArgType::Team: {
					message.Args.emplace_back(ServerMessageTeam{packet.ReadValue<std::uint8_t>()});
					break;
				}
				default: {
					return false;
				}
			}
		}
		return true;
	}

	String MpLevelHandler::FormatServerMessage(const ServerMessage& message)
	{
		// Team names stay in English, the same as everywhere else in the game
		auto team = [&message](std::size_t index) {
			return GetTeamName(message.GetTeam(index));
		};

		switch (message.Type) {
			case ServerMessageType::Text:
				return message.GetText(0);
			case ServerMessageType::GameWillBeginShortly:
				// TRANSLATORS: Message shown to all players in multiplayer when the pre-game phase of a round starts, keep the leading line breaks
				return _("\n\nThe game will begin shortly!");
			case ServerMessageType::ChampionshipWon:
				// TRANSLATORS: Message shown to all players in multiplayer when a player reaches the target points of the whole playlist, {} is player name, keep the leading line breaks
				return _f("\n\n{} won the championship!", message.GetText(0));
			case ServerMessageType::FirstToReachPointsWins:
				// TRANSLATORS: Message shown to all players when the overtime starts, {} is the score that wins it, keep the leading line breaks
				return _f("\n\nFirst to reach {} points wins!", message.GetNumber(0));
			case ServerMessageType::TeamsRebalanced:
				// TRANSLATORS: Message shown to all players in multiplayer when players were moved between teams to even them out, keep the leading line breaks
				return _("\n\nTeams have been rebalanced");
			case ServerMessageType::CtfFlagTaken:
				// TRANSLATORS: Message shown to all players in Capture the Flag, first {} is player name, second {} is the team color name in English (Blue, Red, Green or Yellow), keep the leading line breaks
				return _f("\n\n{} took the {} flag!", message.GetText(0), team(1));
			case ServerMessageType::CtfFlagReturned:
				// TRANSLATORS: Message shown to all players in Capture the Flag when the flag carrier dies or leaves, which returns the flag to its base, {} is the team color name in English (Blue, Red, Green or Yellow), keep the leading line breaks
				return _f("\n\nThe {} flag was returned", team(0));
			case ServerMessageType::CtfFlagCaptured:
				// TRANSLATORS: Message shown to all players in Capture the Flag, both {} are team color names in English (Blue, Red, Green or Yellow), keep the leading line breaks
				return _f("\n\n{} team captured the {} flag!", team(0), team(1));
			case ServerMessageType::RaceFinishedFirst:
				// TRANSLATORS: Message shown to all players in a multiplayer race when the first player finishes, first {} is player name, second {} is number of seconds left for the others, keep the line breaks
				return _f("\n\n{} finished the race!\n{} seconds remaining", message.GetText(0), message.GetNumber(1));
			case ServerMessageType::RaceFinished:
				// TRANSLATORS: Message shown to all players in a multiplayer race, first {} is player name, second {} is the finishing position as a number followed by the dot (e.g. "2." for second), keep the leading line breaks
				return _f("\n\n{} finished {}.", message.GetText(0), message.GetNumber(1));
			case ServerMessageType::WinnerIs:
				// TRANSLATORS: Message shown to all players in multiplayer at the end of a round, {} is player name, keep the leading line breaks
				return _f("\n\nWinner is {}", message.GetText(0));
			case ServerMessageType::TeamWins:
				// TRANSLATORS: Message shown to all players in multiplayer at the end of a round in team game modes, {} is the team color name in English (Blue, Red, Green or Yellow), keep the leading line breaks
				return _f("\n\n{} team wins!", team(0));
			case ServerMessageType::Overtime:
				// TRANSLATORS: Message shown to all players when the time limit runs out and nobody won yet, keep the leading line breaks
				return _("\n\nOvertime!");
			case ServerMessageType::RoundEndedInDraw:
				// TRANSLATORS: Message shown to all players in multiplayer when the time runs out in team game modes and no team leads, keep the leading line breaks
				return _("\n\nThe round ended in a draw");

			case ServerMessageType::ControlPointCaptured:
				// TRANSLATORS: Message shown to all players in Domination when a team captured a control point, first {} is the team color name in English (Blue, Red, Green or Yellow), second {} is the name of the control point, keep the leading line breaks
				return _f("\n\n{} team captured {}!", team(0), message.GetText(1));
			case ServerMessageType::ControlPointCapturedUnnamed: {
				// TRANSLATORS: Default name of a control point in Domination, {} is its number
				String pointName = _f("Control Point {}", message.GetNumber(1));
				return _f("\n\n{} team captured {}!", team(0), pointName);
			}
			case ServerMessageType::FlagRunTookFlag:
				// TRANSLATORS: Message shown to all players in Flag Run when a player took the flag, {} is player name, keep the leading line breaks
				return _f("\n\n{} took the flag!", message.GetText(0));
			case ServerMessageType::FlagRunOutOfTime:
				// TRANSLATORS: Message shown to all players in Flag Run when the flag carrier ran out of time, {} is player name, keep the leading line breaks
				return _f("\n\n{} ran out of time!", message.GetText(0));
			case ServerMessageType::FlagRunPassedFlag:
				// TRANSLATORS: Message shown to all players in Flag Run when an injured carrier passed the flag, first {} is name of the carrier, second {} name of the teammate, keep the leading line breaks
				return _f("\n\n{} passed the flag to {}!", message.GetText(0), message.GetText(1));
			case ServerMessageType::FlagRunScored:
				// TRANSLATORS: Message shown to all players in Flag Run when the flag was delivered, first {} is player name, second {} is number of points, keep the leading line breaks
				return _f("\n\n{} scored {} points!", message.GetText(0), message.GetNumber(1));
			case ServerMessageType::FlagRunStoleFlag:
				// TRANSLATORS: Message shown to all players in Flag Run when a player stole the flag, {} is player name, keep the leading line breaks
				return _f("\n\n{} stole the flag!", message.GetText(0));
			case ServerMessageType::HeadHuntersDelivered:
				// TRANSLATORS: Message shown to all players in Head Hunters when gems were delivered, first {} is player name, second {} is number of gems, third {} is number of points, keep the leading line breaks
				return _f("\n\n{} delivered {} gems for {} points!", message.GetText(0), message.GetNumber(1), message.GetNumber(2));
			case ServerMessageType::PlayerIsOut:
				// TRANSLATORS: Message shown to all players in Last Rabbit Standing modes when a player lost all lives, {} is player name, keep the leading line breaks
				return _f("\n\n{} is out!", message.GetText(0));
			case ServerMessageType::PlayerPosition:
				// TRANSLATORS: Message in the console of all players in Last Rabbit Standing modes when a player didn't roast anybody for 2 minutes, first {} is player name, the others are tile coordinates of the player
				return _f("*** {} is currently at position {}, {}", message.GetText(0), message.GetNumber(1), message.GetNumber(2));
			case ServerMessageType::PestilenceRandomZombie:
				// TRANSLATORS: Chat message in Pestilence when no zombie roasted anybody for 2 minutes and a random player becomes a zombie
				return _("*** No kills by zombies for 2 minutes means random new zombie");
			case ServerMessageType::PestilenceLastSurvivor:
				// TRANSLATORS: Message shown to all players in Pestilence when the last human was infected, {} is player name, keep the leading line breaks
				return _f("\n\n{} was the last survivor!", message.GetText(0));
			case ServerMessageType::PestilenceBecameZombie:
				// TRANSLATORS: Message shown to all players in Pestilence when a player was infected, {} is player name, keep the leading line breaks
				return _f("\n\n{} became a zombie!", message.GetText(0));
			case ServerMessageType::JailbreakPrisonersReleased:
				// TRANSLATORS: Message in the console of all players in Jailbreak when the jails open
				return _("*** All prisoners have been released");
			case ServerMessageType::JailbreakTeamScored:
				// TRANSLATORS: Message in the console of all players in Jailbreak when all enemies are jailed, {} is the team color name in English (Blue, Red, Green or Yellow)
				return _f("*** {} Team scored a point", team(0));
			case ServerMessageType::RoastTagLostRingIdle:
				// TRANSLATORS: Message shown to all players in Roast Tag when the player holding the ring roasted nobody for too long, {} is player name, keep the leading line breaks
				return _f("\n\n{} lost the ring for being idle!", message.GetText(0));
			case ServerMessageType::RoastTagHasRing:
				// TRANSLATORS: Message shown to all players in Roast Tag when a player takes the ring, {} is player name, keep the leading line breaks
				return _f("\n\n{} has the ring!", message.GetText(0));

			case ServerMessageType::IdleSpectate:
				// TRANSLATORS: Alert in multiplayer, shown to a player who was moved to spectate mode for inactivity
				return _("\n\nYou were idle, so you are spectating now");
			case ServerMessageType::IdleSpectateHelp:
				// TRANSLATORS: Message in the console in multiplayer, shown to a player who was moved to spectate mode for inactivity, "Fire" is the name of the action
				return _("You were idle for too long, so you are spectating now. Hold Fire or choose \"Join Game\" in the pause menu to play again.");
			case ServerMessageType::ScriptsDisabledSpectate:
				// TRANSLATORS: Alert in multiplayer, shown to a player who can only spectate because the level needs scripts, which are disabled in the options
				return _("\n\nScripts are disabled, so you can only spectate");
			case ServerMessageType::ScriptsDisabledHelp:
				// TRANSLATORS: Message in the console in multiplayer, shown to a player who can only spectate because the level needs scripts
				return _("This level requires scripting, which is disabled in your options. You can only spectate until a level without a script is played.");
			case ServerMessageType::RaceAlreadyFinished:
				return _("You have already finished the race, you can play again in the next round");
			case ServerMessageType::CannotJoinNow:
				return _("You cannot join the game right now");
			case ServerMessageType::CheatsNotAllowed:
				return _("Cheats are not allowed in current context");
			case ServerMessageType::TeamJoined:
				// TRANSLATORS: Message in the console after the player changed team, {} is the team color name in English (Blue, Red, Green or Yellow)
				return _f("You joined the {} team", team(0));
			case ServerMessageType::CannotChangeTeam:
				return _("Cannot change team right now");
			case ServerMessageType::TeamUsage:
				// TRANSLATORS: Help for the /team command in the console, keep the command and the words in <> as they are
				return _("Usage: /team <blue|red|green|yellow|auto>");
			case ServerMessageType::TeamsOnlyInTeamModes:
				return _("Teams are only used in team game modes");
			case ServerMessageType::TeamsRebalancedReply:
				// TRANSLATORS: Reply in the console to the /balance command of a server admin
				return _("Teams rebalanced");
			case ServerMessageType::SetTeamUsage:
				// TRANSLATORS: Help for the /setteam command in the console, keep the command and the team names as they are, <player#> stands for the player number
				return _("Usage: /setteam <player#> <blue|red|green|yellow>");
			case ServerMessageType::PlayerMovedToTeam:
				// TRANSLATORS: Reply in the console to the /setteam command of a server admin, first {} is player number, second {} is the team color name in English (Blue, Red, Green or Yellow)
				return _f("Player {} moved to the {} team", message.GetNumber(0), team(1));
			case ServerMessageType::PlayerNotFound:
				return _("Player not found");
			case ServerMessageType::TeamCountOutOfRange:
				// TRANSLATORS: Reply in the console to the /set teamcount command of a server admin, {} is the maximum number of teams
				return _f("Value out of range (2-{})", message.GetNumber(0));
			case ServerMessageType::SpectateFocusUsage:
				// TRANSLATORS: Help for the /focus command in the console, keep the command, "#" and "off" as they are, <#player|name|off> stands for the player number or name
				return _("Usage: /focus <#player|name|off>");
			case ServerMessageType::SpectateFocusStarted:
				// TRANSLATORS: Message in the console of all players in multiplayer when an admin locked the camera of all spectators onto a player, {} is player name
				return _f("An admin locked the camera of all spectators onto {}", message.GetText(0));
			case ServerMessageType::SpectateFocusEnded:
				// TRANSLATORS: Message in the console of all players in multiplayer when an admin released the camera of the spectators
				return _("Spectators can watch anyone again");
			case ServerMessageType::SpectateFocusLost:
				// TRANSLATORS: Message in the console of all players in multiplayer when the player all spectators watched left the game, {} is player name
				return _f("{} left the game, spectators can watch anyone again", message.GetText(0));
			case ServerMessageType::SpectateFocusNotPlaying:
				// TRANSLATORS: Reply in the console to the /focus command of a server admin, {} is player name
				return _f("{} is not in the game, spectators can only watch players", message.GetText(0));
			case ServerMessageType::CommandNotAllowed:
				// TRANSLATORS: Reply in the console to a command that only some admins can use
				return _("You aren't allowed to use this command");
			case ServerMessageType::PrivateMessage:
				// TRANSLATORS: Message in the console an admin sent only to this player, first {} is name of the admin, second {} is the message, keep \f[...] formatting as it is
				return _f("\f[c:#907060]{} (only to you):\f[/c] {}", message.GetText(0), message.GetText(1));
			case ServerMessageType::ChatMuted: {
				StringView timeLeft = message.GetText(0);
				StringView reason = message.GetText(1);
				// TRANSLATORS: Reply in the console if an admin doesn't let the player write messages, {} is the time left (e.g. "1h 30m")
				String text = (timeLeft.empty() ? String(_("You aren't allowed to write messages here")) : _f("You aren't allowed to write messages here for another {}", timeLeft));
				return (reason.empty() ? text : String(text + " - "_s + reason));
			}

			case ServerMessageType::PollStartedRestart:
				// TRANSLATORS: Message in the console of all players in multiplayer, keep /yes and \f[...] formatting as it is
				return _("Poll started to \f[c:#777777]restart playlist\f[/c], type \f[c:#587050]/yes\f[/c] to vote");
			case ServerMessageType::PollStartedResetPoints:
				// TRANSLATORS: Message in the console of all players in multiplayer, keep /yes and \f[...] formatting as it is
				return _("Poll started to \f[c:#777777]reset points\f[/c], type \f[c:#587050]/yes\f[/c] to vote");
			case ServerMessageType::PollStartedSkip:
				// TRANSLATORS: Message in the console of all players in multiplayer, keep /yes and \f[...] formatting as it is
				return _("Poll started to \f[c:#777777]skip current level\f[/c], type \f[c:#587050]/yes\f[/c] to vote");
			case ServerMessageType::PollAlreadyActive:
				// TRANSLATORS: Reply in the console to the /vote command in multiplayer, {} is number of seconds
				return _f("Another poll is already active, please wait {} seconds", message.GetNumber(0));
			case ServerMessageType::PollUnsupportedType:
				// TRANSLATORS: Reply in the console to the /vote command in multiplayer, {} is the poll type the player typed
				return _f("Unsupported poll type \"{}\"", message.GetText(0));
			case ServerMessageType::PollCancelled:
				// TRANSLATORS: Message in the console of all players in multiplayer when an admin cancelled the poll
				return _("Active poll has been cancelled");
			case ServerMessageType::PollVoted:
				// TRANSLATORS: Reply in the console to the /yes command in multiplayer
				return _("Successfully voted");
			case ServerMessageType::PollAlreadyVoted:
				// TRANSLATORS: Reply in the console to the /yes command in multiplayer
				return _("Already voted");
			case ServerMessageType::PollNotActive:
				// TRANSLATORS: Reply in the console to the /yes command in multiplayer
				return _("No poll is active");
			case ServerMessageType::PollAccepted:
				// TRANSLATORS: Message in the console of all players in multiplayer when the poll passed
				return _("Poll accepted, the majority of players voted yes");
			case ServerMessageType::PollNotEnoughVotes:
				// TRANSLATORS: Message in the console of all players in multiplayer when the poll didn't pass
				return _("Not enough votes to pass the poll");

			default:
				return {};
		}
	}

	void MpLevelHandler::SendMessage(const Peer& peer, UI::MessageLevel level, const ServerMessage& message)
	{
		SendServerMessage(peer, ServerMessageDisplay::Console, level, message);
	}

	void MpLevelHandler::SendMessageToAllPlayers(const ServerMessage& message)
	{
		// The same as SendMessageToAll(), only each client formats it on its own
		if (!_isLocalSession) {
			BroadcastServerMessage(ServerMessageDisplay::Console, UI::MessageLevel::Chat, message, [this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->IsAuthenticated);
			});
		}

		InvokeAsync([this, text = FormatServerMessage(message)]() mutable {
			_console->WriteLine(UI::MessageLevel::Info, text);
		});
	}

	void MpLevelHandler::SendServerMessage(const Peer& peer, ServerMessageDisplay display, UI::MessageLevel level, const ServerMessage& message)
	{
		if (!peer.IsValid() || _isLocalSession) {
			// The server console or a player on this machine
			String text = FormatServerMessage(message);
			if (display == ServerMessageDisplay::Alert) {
				ShowLevelText(text);
			} else {
				SendMessage(peer, level, StringView(text));
			}
			return;
		}

		MemoryStream packet(16);
		WriteServerMessage(packet, display, level, message);
		_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::ServerMessage, packet);
	}

	void MpLevelHandler::BroadcastServerMessage(ServerMessageDisplay display, UI::MessageLevel level, const ServerMessage& message, Function<bool(const Peer&)>&& predicate)
	{
		MemoryStream packet(16);
		WriteServerMessage(packet, display, level, message);
		_networkManager->SendTo(Death::move(predicate), NetworkChannel::Main, (std::uint8_t)ServerPacketType::ServerMessage, packet);
	}

	void MpLevelHandler::ShowCountdownToAllPlayers(std::int32_t secsLeft)
	{
		static_cast<UI::Multiplayer::MpHUD*>(_hud.get())->ShowCountdown(secsLeft);

		if (_isServer && !_isLocalSession) {
			MemoryStream packet(6);
			packet.WriteValue<std::uint8_t>((std::uint8_t)LevelPropertyType::Countdown);
			packet.WriteVariableInt32(secsLeft);
			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelLoaded);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
		}
	}

	void MpLevelHandler::SetPlayerSpectateMode(Actors::Player* player, SpectateMode mode)
	{
		if DEATH_UNLIKELY(!_isServer) {
			return;
		}

		auto& serverConfig = _networkManager->GetServerConfiguration();
		auto* mpPlayer = static_cast<MpPlayer*>(player);
		auto peerDesc = mpPlayer->GetPeerDescriptor();
		std::uint32_t playerIndex = mpPlayer->_playerIndex;

		// A client that doesn't run the script of the level only watches it, by whatever way it would join
		if ((mode & SpectateMode::Mask) == SpectateMode::None && IsScriptMissingFor(*peerDesc)) {
			return;
		}

		// It goes on elsewhere, and it can follow somebody anywhere
		RestoreCameraLimit(player);

		// This replaces the player actor, so its progression (weapons, ammo, upgrades, lives, score, gems) would
		// otherwise be lost - toggling spectate mode or changing character in co-op would reset the player back to a
		// bare Blaster. Snapshot it here and let the new actor restore it in MpPlayer::OnActivatedAsync; the spawn
		// packet below forwards the same snapshot to the owning client. Player::PrepareLevelCarryOver() is called
		// explicitly, because RemotePlayerOnServer overrides it to return an empty struct.
		peerDesc->CarryOver = mpPlayer->Player::PrepareLevelCarryOver();
		peerDesc->HasCarryOver = true;
		bool wasPlaying = (peerDesc->IsSpectating == SpectateMode::None);
		// Forced to spectate because it's out, not because it came when nobody can join
		bool wasOut = ((peerDesc->IsSpectating & SpectateMode::Mask) == SpectateMode::Forced && peerDesc->ModeParticipant &&
			_levelState == LevelState::Running);
		if (wasPlaying && _levelState == LevelState::Running) {
			// It starts again elsewhere, also as another character, what it carried for its team doesn't go along
			for (auto& flag : _ctfFlags) {
				if (flag.State == CtfFlagState::Carried && flag.CarrierPlayerIndex == playerIndex) {
					ReturnCtfFlag(flag);
					ShowAlertToAllPlayers(ServerMessage(ServerMessageType::CtfFlagReturned, ServerMessageTeam{flag.Team}));
					SyncTeamScores();
				}
			}
			peerDesc->ModeFlags &= ~(std::uint8_t)GameModes::PlayerModeFlags::CarriesFlag;
			ClearCarried(*peerDesc);
		}
		if (wasPlaying) {
			peerDesc->CarriedHealth = (IsCompetitiveRoundRunning() ? std::max<std::int32_t>(player->_health, 0) : 0);
		}

		// Remove player from active players list
		for (std::size_t i = 0; i < _players.size(); i++) {
			if (_players[i] == player) {
				_players.eraseUnordered(i);
				break;
			}
		}
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			_scripts->OnPlayerRemoved(player);
		}
#endif

		// Destroy the previous player actor
		Vector2f playerPos = player->_pos;
		player->SetState(Actors::ActorState::IsDestroyed, true);

		// Notify all clients to destroy the actor
		if (!_isLocalSession) {
			MemoryStream packetDestroy(4);
			packetDestroy.WriteVariableUint32(playerIndex);
			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::DestroyRemoteActor, packetDestroy);
			ForgetReplicatedActor((std::uint32_t)playerIndex);
		}

		// The shared checkpoint of cooperation, as for a player who joins. Before the new actor takes the place of the old one,
		// the client has to know of the end of a limit first.
		bool isCooperation = (serverConfig.GameMode == MpGameMode::Cooperation);
		bool spawnedAtCheckpoint = false;
		Vector2f checkpointPos, spawnPosition;
		if (isCooperation && (mode & SpectateMode::Mask) == SpectateMode::None) {
			spawnedAtCheckpoint = (_lastCheckpointPos != Vector2f::Zero);
			checkpointPos = (spawnedAtCheckpoint ? _lastCheckpointPos : GetSpawnPoint(peerDesc->PreferredPlayerType, peerDesc->Team));
			spawnPosition = KeepInLimitedView(checkpointPos);
		}

		// Spawn new player actor according to spectate mode
		std::shared_ptr<MpPlayer> newPlayer;
		MpPlayer* ptr;

		if (peerDesc->RemotePeer) {
			newPlayer = std::make_shared<RemotePlayerOnServer>(peerDesc);
		} else {
			newPlayer = std::make_shared<LocalPlayerOnServer>(peerDesc);
		}
		ptr = newPlayer.get();

		// Apply new spectating mode
		peerDesc->IsSpectating = mode;

		if (!peerDesc->RemotePeer && (mode & SpectateMode::Mask) == SpectateMode::None) {
			// The local player stopped spectating, so drop whoever it was following
			StopSpectateFollow();
		}

		if ((mode & SpectateMode::Mask) != SpectateMode::None) {
			// Admins aren't marked, a client knows its rights and they can change meanwhile, see IsSpectateFreeCameraAllowed()
			if (serverConfig.EnableFreeCamera) {
				peerDesc->IsSpectating |= SpectateMode::FreeCamera;
			}

			// Initialize the actor as spectator
			std::uint8_t playerParams[2] = { (std::uint8_t)PlayerType::Spectate, (std::uint8_t)playerIndex };
			ptr->OnActivated(Actors::ActorActivationDetails(this,
				Vector3i((std::int32_t)playerPos.X, (std::int32_t)playerPos.Y, PlayerZ - playerIndex),
				playerParams));
			ptr->_controllableExternal = true;
		} else {
			// Initialize the actor as real player
			// Before activating, so the player is recolored for the team and starts at a position of it. Another character
			// of a player who plays already stays in its team, so does a player who was out and got a life of the team.
			if ((!wasPlaying && !wasOut) || peerDesc->Team >= GetTeamCount()) {
				ResolveTeamOfNewPlayer(ptr);
			}
			if (!isCooperation) {
				checkpointPos = spawnPosition = GetSpawnPoint(peerDesc->PreferredPlayerType, peerDesc->Team);
			}
			std::uint8_t playerParams[2] = { (std::uint8_t)peerDesc->PreferredPlayerType, (std::uint8_t)playerIndex };
			ptr->OnActivated(Actors::ActorActivationDetails(this,
				Vector3i((std::int32_t)spawnPosition.X, (std::int32_t)spawnPosition.Y, PlayerZ - playerIndex),
				playerParams));
			// Where it comes back after a death, it can be spawned next to somebody else
			ptr->_checkpointPos = checkpointPos;
			ApplyInitialHealth(ptr);
			ApplyCarriedHealth(ptr);

			// This used to be assigned to the previous (destroyed) actor, so the new one kept the default and could
			// always move - a spectator revived when a round starts (typically everyone who finished the previous
			// race) could run off during the countdown while the others were held, and the join cooldown never applied
			if (IsCompetitiveRoundRunning() && serverConfig.JoinCooldownSecs > 0) {
				peerDesc->JoinCooldownFrames = serverConfig.JoinCooldownSecs * FrameTimer::FramesPerSecond;
				ptr->_controllableExternal = false;
			} else {
				peerDesc->JoinCooldownFrames = 0.0f;
				ptr->_controllableExternal = _controllableExternal;
			}

			// Spawned at the start again, so the lap clock and the progress along the track start over too - a lap
			// timestamp kept from before (possibly from an earlier level) refused the next lap as "twice in a row"
			peerDesc->LapsElapsedFrames = _elapsedFrames;
			peerDesc->LapStarted = TimeStamp::Now();
			peerDesc->RaceProgress = 0.0f;
			peerDesc->SpawnedFrames = _elapsedFrames;
		}

		peerDesc->Player = ptr;
		// The last position is the one of the previous actor
		peerDesc->AntiCheat.Movement.Reset();
		peerDesc->AntiCheat.CameraPosUntilMs = GetAntiCheatTimeMs() + AntiCheatSpawnGraceMs;
		for (auto& move : peerDesc->AntiCheat.UnexplainedMoves) {
			move.CanBeReturned = false;
		}
		_players.push_back(ptr);
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr && (mode & SpectateMode::Mask) == SpectateMode::None) {
			// The look the script gave the previous actor goes on, the others are told of it again
			_scripts->GetPlayerBackingStore(ptr);
		}
#endif

		_suppressRemoting = true;
		AddActor(newPlayer);
		_suppressRemoting = false;

		// First, create new controllable player if needed, then create remote actor for other clients
		if (peerDesc->RemotePeer) {
			// Remote client
			std::uint8_t flags = 0x10; // Skip fade-in transition
			if (ptr->_controllable) {
				flags |= 0x01;
			}
			if (ptr->_controllableExternal) {
				flags |= 0x02;
			}

			MemoryStream packet2(16);
			packet2.WriteVariableUint32(playerIndex);
			packet2.WriteValue<std::uint8_t>((std::uint8_t)ptr->_playerType);
			packet2.WriteVariableInt32(ptr->_health);
			packet2.WriteValue<std::uint8_t>(flags);
			packet2.WriteValue<std::uint8_t>(peerDesc->Team);
			packet2.WriteVariableInt32((std::int32_t)ptr->_pos.X);
			packet2.WriteVariableInt32((std::int32_t)ptr->_pos.Y);
			// Forward carried-over progression to the client (flag = 0 if none). The server-side player applies
			// it in MpPlayer::OnActivatedAsync (after the base reset); clear the flag once serialized.
			bool hadCarryOver = peerDesc->HasCarryOver;
			packet2.WriteValue<std::uint8_t>(hadCarryOver ? 1 : 0);
			if (hadCarryOver) {
				WriteCarryOver(packet2, peerDesc->CarryOver);
			}
			peerDesc->HasCarryOver = false;

			_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::CreateControllablePlayer, packet2);

			if (ptr->_playerType != PlayerType::Spectate) {
				if (hadCarryOver) {
					SyncPlayerInventoryToPeer(ptr);
				}
				SendPlayerStatsToPeer(ptr);
			}
		} else {
			// Local player - the snapshot taken above was already applied by the new actor, so drop it (otherwise a
			// later in-level respawn would restore this stale state)
			peerDesc->HasCarryOver = false;

			// The part of the screen goes by the index
			std::size_t viewportIndex = _assignedViewports.size();
			for (std::size_t i = 0; i < _assignedViewports.size(); i++) {
				if (_assignedViewports[i]->_targetActor == player) {
					viewportIndex = i;
					break;
				}
			}
			UnassignViewport(player);
			AssignViewport(ptr);
			if (viewportIndex < _assignedViewports.size()) {
				std::swap(_assignedViewports[viewportIndex], _assignedViewports.back());
			}
			CommitViewports();
		}

		if (!_isLocalSession) {
			MemoryStream packet3;
			InitializeCreateRemoteActorPacket(packet3, playerIndex, ptr);

			_networkManager->SendTo([this, self = peerDesc->RemotePeer](const Peer& peer) {
				if (peer == self) {
					return false;
				}
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::CreateRemoteActor, packet3);

			MemoryStream packet4;
			InitializeMarkRemoteActorAsPlayerPacket(packet4, playerIndex, *peerDesc);

			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::MarkRemoteActorAsPlayer, packet4);
		}

		if (peerDesc->RemotePeer) {
			MemoryStream packet5(6);
			packet5.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Spectate);
			packet5.WriteVariableUint32(playerIndex);
			packet5.WriteValue<std::uint8_t>((std::uint8_t)peerDesc->IsSpectating);
			_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet5);
		}

		BroadcastPlayerSpectateState(ptr);

		if ((mode & SpectateMode::Mask) == SpectateMode::None) {
			// Player is now active again - apply game mode effects
			ApplyGameModeToPlayer(serverConfig.GameMode, ptr);
			if (_gameMode != nullptr && _levelState == LevelState::Running) {
				_gameMode->OnPlayerSpawned(*this, ptr);
			}

			if (spawnedAtCheckpoint) {
				// With the light it was activated in, see SynchronizePeers()
				ptr->SetCheckpointAmbientLight(_lastCheckpointLight);
				LevelHandler::SetAmbientLight(ptr, _lastCheckpointLight);
				HandlePlayerSetAmbientLight(ptr, _lastCheckpointLight, /*applyNow:*/ true, /*asCheckpoint:*/ true);
			}

			// The player is invulnerable for a short time after spawning
			ptr->SetInvulnerability(serverConfig.SpawnInvulnerableSecs * FrameTimer::FramesPerSecond, Actors::Player::InvulnerableType::Blinking);
		}

		if (wasPlaying && (mode & SpectateMode::Mask) != SpectateMode::None && _levelState == LevelState::Running) {
			// What the others need to win doesn't stay with a spectator
			DropAllTreasure(*peerDesc, playerPos);
			if (_gameMode != nullptr) {
				_gameMode->OnPlayerLeft(*this);
			}
		}

		if DEATH_UNLIKELY(_levelState == LevelState::WaitingForMinPlayers) {
			// Spectators don't count towards the minimum, so this changes how many players are still missing. Only a
			// joining or leaving peer updated it before, so a spectator who joined the game didn't start the round.
			_waitingForPlayerCount = (std::int32_t)serverConfig.MinPlayerCount - GetNonSpectatePlayerCount();
			SendLevelStateToAllPlayers();
		}
	}

	void MpLevelHandler::RequestSpectateMode(bool enable)
	{
		if DEATH_UNLIKELY(_players.empty()) {
			return;
		}

		if (_isServer) {
			for (auto& [playerPeer, peerDesc] : _networkManager->GetPeers()) {
				if (peerDesc->RemotePeer) {
					continue;
				}
				// The same rules as for a remote player (see HandleClientPacketPlayerSpectateRequest())
				bool isSpectating = ((peerDesc->IsSpectating & SpectateMode::Mask) != SpectateMode::None);
				if (peerDesc->Player == nullptr || enable == isSpectating || (!enable && !CanLeaveSpectateMode(playerPeer, *peerDesc)) ||
					(enable && peerDesc->Player->_health <= 0 && IsCompetitiveRoundRunning())) {
					continue;
				}
				SetPlayerSpectateMode(peerDesc->Player, enable ? SpectateMode::Requested : SpectateMode::None);
			}
			if (enable) {
				CheckGameEnds();
			}
		} else {
			MemoryStream packet(5);
			packet.WriteVariableUint32(_lastSpawnedActorId);
			packet.WriteValue<std::uint8_t>(enable ? 1 : 0);
			_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::PlayerSpectateRequest, packet);
		}
	}

	bool MpLevelHandler::IsSpectating()
	{
		for (auto& [playerPeer, peerDesc] : _networkManager->GetPeers()) {
			if (!peerDesc->RemotePeer && peerDesc->Player) {
				return (peerDesc->IsSpectating != SpectateMode::None);
			}
		}
		return false;
	}

	bool MpLevelHandler::IsSpectateAvailable() const
	{
		return _networkManager->GetServerConfiguration().EnableSpectate;
	}

	void MpLevelHandler::CollectSpectateFollowCandidates(SmallVector<std::uint32_t, 0>& candidates) const
	{
		candidates.clear();

		if (_isServer) {
			for (auto* player : _players) {
				auto peerDesc = static_cast<const MpPlayer*>(player)->GetPeerDescriptor();
				if (peerDesc == nullptr || peerDesc->IsSpectating != SpectateMode::None) {
					continue;
				}
				candidates.push_back(player->_playerIndex);
			}
		} else {
			// The local player is the spectator itself, and it's not in _playerNames anyway
			for (const auto& [actorId, playerName] : _playerNames) {
				if (playerName.IsSpectating || actorId == _lastSpawnedActorId) {
					continue;
				}
				if (_remoteActors.find(actorId) == _remoteActors.end()) {
					continue;
				}
				candidates.push_back(actorId);
			}
		}

		// Both sources are hash maps, so the order they come out in is arbitrary and would shuffle between frames -
		// sort them, so pressing the button twice reliably lands on the same player
		nCine::sort(candidates.begin(), candidates.end());
	}

	StringView MpLevelHandler::GetSpectateFollowPlayerName() const
	{
		return GetSpectatablePlayerName(_spectateFollowActorId);
	}

	StringView MpLevelHandler::GetSpectatablePlayerName(std::uint32_t actorId) const
	{
		if (actorId == SpectateFreeCamera) {
			return {};
		}

		if (_isServer) {
			for (auto* player : _players) {
				if ((std::uint32_t)player->_playerIndex == actorId) {
					auto peerDesc = static_cast<const MpPlayer*>(player)->GetPeerDescriptor();
					return (peerDesc != nullptr ? StringView(peerDesc->PlayerName) : StringView{});
				}
			}
		} else {
			auto it = _playerNames.find(actorId);
			if (it != _playerNames.end()) {
				return it->second.Name;
			}
		}

		return {};
	}

	std::uint8_t MpLevelHandler::GetSpectateFollowPlayerTeam() const
	{
		return GetSpectatablePlayerTeam(_spectateFollowActorId);
	}

	std::uint8_t MpLevelHandler::GetSpectatablePlayerTeam(std::uint32_t actorId) const
	{
		if (actorId == SpectateFreeCamera) {
			return 0;
		}

		if (_isServer) {
			for (auto* player : _players) {
				if ((std::uint32_t)player->_playerIndex == actorId) {
					auto peerDesc = static_cast<const MpPlayer*>(player)->GetPeerDescriptor();
					return (peerDesc != nullptr ? peerDesc->Team : (std::uint8_t)0);
				}
			}
		} else {
			auto it = _playerNames.find(actorId);
			if (it != _playerNames.end()) {
				return it->second.Team;
			}
		}

		return 0;
	}

	void MpLevelHandler::GetSpectatablePlayerState(std::uint32_t actorId, bool& isBusy, std::uint8_t& modeFlags) const
	{
		constexpr RemotePlayerOnServer::PlayerFlags BusyFlags = RemotePlayerOnServer::PlayerFlags::InMenu | RemotePlayerOnServer::PlayerFlags::InConsole;

		isBusy = false;
		modeFlags = 0;
		if (_isServer) {
			for (auto* player : _players) {
				if ((std::uint32_t)player->_playerIndex == actorId) {
					auto peerDesc = static_cast<const MpPlayer*>(player)->GetPeerDescriptor();
					if (peerDesc != nullptr) {
						modeFlags = peerDesc->ModeFlags;
					}
					if (auto* remotePlayer = runtime_cast<RemotePlayerOnServer>(player)) {
						isBusy = ((remotePlayer->Flags & BusyFlags) != RemotePlayerOnServer::PlayerFlags::None);
					}
					break;
				}
			}
		} else {
			auto it = _playerNames.find(actorId);
			if (it != _playerNames.end()) {
				isBusy = ((it->second.Flags & 0x01) != 0);
				modeFlags = it->second.ModeFlags;
			}
		}
	}

	bool MpLevelHandler::TryGetSpectatablePlayerPos(std::uint32_t actorId, Vector2f& pos) const
	{
		if (_isServer) {
			for (auto* player : _players) {
				if ((std::uint32_t)player->_playerIndex != actorId) {
					continue;
				}
				auto peerDesc = static_cast<const MpPlayer*>(player)->GetPeerDescriptor();
				if (peerDesc != nullptr && peerDesc->IsSpectating == SpectateMode::None) {
					// Where it's drawn
					auto* remotePlayer = runtime_cast<RemotePlayerOnServer>(player);
					pos = (remotePlayer != nullptr ? remotePlayer->GetDisplayPos() : player->GetPos());
					return true;
				}
				break;
			}
		} else {
			auto it = _playerNames.find(actorId);
			if (it != _playerNames.end() && !it->second.IsSpectating) {
				auto it2 = _remoteActors.find(actorId);
				if (it2 != _remoteActors.end()) {
					pos = it2->second->GetPos();
					return true;
				}
			}
		}

		return false;
	}

	bool MpLevelHandler::GetSpectateFollowPlayerPos(Vector2f& pos)
	{
		if (_spectateFollowActorId == SpectateFreeCamera) {
			return false;
		}
		if (TryGetSpectatablePlayerPos(_spectateFollowActorId, pos)) {
			return true;
		}

		// The followed player is gone - disconnected, crossed the finish line (race finishers are put into spectate
		// mode) or started spectating itself. Move on to whoever is still playing rather than leaving the camera
		// parked where they were; the free camera is only handed back when there is nobody left to watch.
		std::uint32_t lostActorId = _spectateFollowActorId;
		_spectateFollowActorId = SpectateFreeCamera;

		SmallVector<std::uint32_t, 0> candidates;
		CollectSpectateFollowCandidates(candidates);
		for (std::uint32_t actorId : candidates) {
			// The list is sorted, so this picks the one right after the lost player and wraps to the first
			if (actorId > lostActorId && TryGetSpectatablePlayerPos(actorId, pos)) {
				_spectateFollowActorId = actorId;
				return true;
			}
		}
		for (std::uint32_t actorId : candidates) {
			if (TryGetSpectatablePlayerPos(actorId, pos)) {
				_spectateFollowActorId = actorId;
				return true;
			}
		}

		return false;
	}

	void MpLevelHandler::CycleSpectateFollow(std::int32_t direction, bool includeFreeCamera)
	{
		SmallVector<std::uint32_t, 0> candidates;
		CollectSpectateFollowCandidates(candidates);

		std::int32_t count = (std::int32_t)candidates.size();
		if (count == 0) {
			_spectateFollowActorId = SpectateFreeCamera;
			return;
		}

		// The free camera is one more step of the cycle, right after the last player, so a single button walks
		// through everyone and then hands the camera back instead of trapping the spectator on the last player
		std::int32_t current = count;
		for (std::int32_t i = 0; i < count; i++) {
			if (candidates[i] == _spectateFollowActorId) {
				current = i;
				break;
			}
		}

		std::int32_t steps = (includeFreeCamera ? count + 1 : count);
		std::int32_t next;
		if (current == count && !includeFreeCamera) {
			// Locked on nobody yet, so the first step lands on either end of the list
			next = (direction >= 0 ? 0 : count - 1);
		} else {
			next = (current + (direction >= 0 ? 1 : -1) + steps) % steps;
		}

		_spectateFollowActorId = (next == count ? SpectateFreeCamera : candidates[next]);
	}

#if defined(WITH_ADMIN_PANEL)
	bool MpLevelHandler::WatchPlayer(std::uint32_t actorId)
	{
		Vector2f pos;
		if (!IsSpectateAvailable() || !TryGetSpectatablePlayerPos(actorId, pos)) {
			return false;
		}
		_spectateWantedActorId = actorId;
		// Does nothing if the player spectates already
		RequestSpectateMode(true);
		return true;
	}

	void MpLevelHandler::UpdateWantedSpectate()
	{
		if (_spectateWantedActorId == SpectateFreeCamera || _players.empty()) {
			return;
		}
		// A client learns from the server that it spectates
		for (auto* player : _players) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();
			if (IsLocalPlayer(player) && peerDesc != nullptr && (peerDesc->IsSpectating & SpectateMode::Mask) != SpectateMode::None) {
				_spectateFollowActorId = _spectateWantedActorId;
				_spectateWantedActorId = SpectateFreeCamera;
				break;
			}
		}
	}
#endif

	void MpLevelHandler::RequestJoinFromSpectate(Actors::Player* player)
	{
		if (!_isServer) {
			// A client has only one player of its own
			RequestSpectateMode(false);
			return;
		}

		// Deferred, it's called while the actors are updated and it replaces the actor of the player
		std::int32_t playerIndex = player->_playerIndex;
		InvokeAsync([this, playerIndex]() {
			Peer localPeer;
			std::shared_ptr<PeerDescriptor> localPeerDesc;
			for (auto& [playerPeer, peerDesc] : _networkManager->GetPeers()) {
				if (!peerDesc->RemotePeer && peerDesc->Player != nullptr && peerDesc->Player->_playerIndex == playerIndex) {
					localPeer = playerPeer;
					localPeerDesc = peerDesc;
					break;
				}
			}
			if (localPeerDesc != nullptr && (localPeerDesc->IsSpectating & SpectateMode::Mask) != SpectateMode::None &&
				CanLeaveSpectateMode(localPeer, *localPeerDesc)) {
				SetPlayerSpectateMode(localPeerDesc->Player, SpectateMode::None);
			}
		});
	}

	bool MpLevelHandler::HasAdminFreeCamera(const PeerDescriptor& peerDesc) const
	{
		return (HasAdminRights(peerDesc.Rights, AdminRights::Spectate) || (_isServer && !peerDesc.RemotePeer));
	}

	bool MpLevelHandler::IsSpectateFreeCameraAllowed(const Actors::Player* player) const
	{
		auto peerDesc = static_cast<const MpPlayer*>(player)->GetPeerDescriptor();
		// Until the spectate state arrives from the server, nothing is known about the flag
		if (peerDesc == nullptr || (peerDesc->IsSpectating & SpectateMode::Mask) == SpectateMode::None ||
			(peerDesc->IsSpectating & SpectateMode::FreeCamera) != SpectateMode::None || HasAdminFreeCamera(*peerDesc)) {
			return true;
		}

		SmallVector<std::uint32_t, 0> candidates;
		CollectSpectateFollowCandidates(candidates);
		return candidates.empty();
	}

	void MpLevelHandler::StopSpectateFollow()
	{
		_spectateFollowActorId = SpectateFreeCamera;
	}

	void MpLevelHandler::BroadcastPlayerSpectateState(const Actors::Multiplayer::MpPlayer* player)
	{
		if (!_isServer || _isLocalSession || player == nullptr) {
			return;
		}

		auto peerDesc = player->GetPeerDescriptor();
		if (peerDesc == nullptr) {
			return;
		}

		// The owning peer is told separately (it also needs the FreeCamera flag), this only keeps everyone else's
		// player list up to date so spectators are left out of the minimap and of the spectator follow cycle
		MemoryStream packet(6);
		packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Spectate);
		packet.WriteVariableUint32(player->_playerIndex);
		packet.WriteValue<std::uint8_t>((std::uint8_t)peerDesc->IsSpectating);

		_networkManager->SendTo([this, self = peerDesc->RemotePeer](const Peer& peer) {
			if (peer == self) {
				return false;
			}
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
	}

	bool MpLevelHandler::CanSpawnPlayers() const
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		return (_enableSpawning && !IsBossFightActive() && (!IsCompetitiveRoundRunning() || serverConfig.AllowJoinDuringRound));
	}

	bool MpLevelHandler::IsBossFightActive() const
	{
		return (_activeBoss != nullptr && !_activeBoss->IsDefeated() && GetGameMode() == MpGameMode::Cooperation);
	}

	void MpLevelHandler::RespawnWaitingPlayers()
	{
		if (!_enableSpawning || _nextLevelType != ExitType::None || _gameMode == nullptr || IsBossFightActive()) {
			return;
		}
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr && GetGameMode() == MpGameMode::Cooperation) {
			for (auto* player : _players) {
				if (player->_health > 0 && _scripts->IsInBossFight(player)) {
					return;
				}
			}
		}
#endif
		for (auto* player : _players) {
			auto* mpPlayer = static_cast<PlayerOnServer*>(player);
			if (player->_health > 0 || player->_playerType == PlayerType::Spectate || (_levelState == LevelState::Running && IsPlayerEliminated(mpPlayer))) {
				continue;
			}
			RespawnDecision respawn = _gameMode->DecideRespawn(*this, mpPlayer);
			Vector2f pos = (respawn.UseCheckpoint ? mpPlayer->_checkpointPos : respawn.SpawnPos);
			// Refused while the death still plays, HandlePlayerDied() decides then
			Vector2f checkpointPos = pos;
			pos = KeepInLimitedView(pos);
			if (!respawn.CanRespawn || !mpPlayer->Respawn(pos)) {
				continue;
			}
			mpPlayer->_checkpointPos = checkpointPos;
			auto peerDesc = mpPlayer->GetPeerDescriptor();
			if (peerDesc->RemotePeer) {
				SendPlayerRespawn(*peerDesc, pos, false);
			} else if (!_isLocalSession) {
				RestoreCameraLimit(mpPlayer);
			}
			if (respawn.InvulnerableSecs > 0.0f) {
				mpPlayer->SetInvulnerability(respawn.InvulnerableSecs * FrameTimer::FramesPerSecond, Actors::Player::InvulnerableType::Blinking);
			}
			peerDesc->SpawnedFrames = _elapsedFrames;
			_gameMode->OnPlayerSpawned(*this, mpPlayer);
		}
	}

	bool MpLevelHandler::IsScriptMissingFor(const PeerDescriptor& peerDesc) const
	{
#if defined(WITH_ANGELSCRIPT)
		return (peerDesc.ScriptsDisabled && _scripts != nullptr && !_scripts->IsScriptTextOverridden());
#else
		return false;
#endif
	}

	bool MpLevelHandler::CanLeaveSpectateMode(const Peer& peer, const PeerDescriptor& peerDesc)
	{
		if (IsScriptMissingFor(peerDesc)) {
			SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::ScriptsDisabledHelp));
			return false;
		}
		if (_levelState == LevelState::Running && peerDesc.Player != nullptr && IsPlayerEliminated(peerDesc.Player)) {
			// Out until the next round, whichever way the player started spectating
			SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::CannotJoinNow));
			return false;
		}
		if (peerDesc.RespawnCooldownFrames > 0.0f) {
			// Every respawn is protected for a while, so they can't be chained
			SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::CannotJoinNow));
			return false;
		}
		if ((peerDesc.IsSpectating & SpectateMode::Mask) != SpectateMode::Forced) {
			return true;
		}

		// Refused requests used to be dropped silently, so the "Join Game" option simply did nothing
		if (peerDesc.RaceFinishOrder != 0) {
			SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::RaceAlreadyFinished));
			return false;
		}
		if (!CanSpawnPlayers()) {
			SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::CannotJoinNow));
			return false;
		}
		return true;
	}

	bool MpLevelHandler::IsCompetitiveRoundRunning() const
	{
		return (_levelState == LevelState::Running && _networkManager->GetServerConfiguration().GameMode != MpGameMode::Cooperation);
	}

	void MpLevelHandler::StartRespawnCooldown(PeerDescriptor& peerDesc) const
	{
		constexpr float MinRoundCooldownSecs = 10.0f;
		// Nothing is gained by it out of a round, but each respawn still creates a new player for everybody
		constexpr float MinCooldownSecs = 1.0f;
		float invulnerableSecs = (float)_networkManager->GetServerConfiguration().SpawnInvulnerableSecs;
		peerDesc.RespawnCooldownFrames = (IsCompetitiveRoundRunning() ? std::max(MinRoundCooldownSecs, invulnerableSecs * 2.0f)
			: MinCooldownSecs) * FrameTimer::FramesPerSecond;
	}

	void MpLevelHandler::ApplyCarriedHealth(MpPlayer* player)
	{
		auto peerDesc = player->GetPeerDescriptor();
		if (peerDesc->CarriedHealth > 0 && IsCompetitiveRoundRunning()) {
			player->_health = std::min(player->_health, peerDesc->CarriedHealth);
		}
		peerDesc->CarriedHealth = 0;
	}

	void MpLevelHandler::MoveIdlePlayerToSpectate(const Peer& peer)
	{
		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if (peerDesc == nullptr || peerDesc->Player == nullptr || peerDesc->IsSpectating != SpectateMode::None) {
			return;
		}

		LOGI("Player {} \"{}\" [{}] started spectating (idle for {} seconds)", peerDesc->Player->_playerIndex, peerDesc->PlayerName,
			peer, (std::int32_t)(peerDesc->IdleElapsedFrames * FrameTimer::SecondsPerFrame));

		// Requested, not Forced, so the player can rejoin whenever they come back and stays out of the next rounds until then
		SetPlayerSpectateMode(peerDesc->Player, SpectateMode::Requested);

		SendServerMessage(peer, ServerMessageDisplay::Alert, UI::MessageLevel::Info, ServerMessage(ServerMessageType::IdleSpectate));
		// The alert fades out before an away player is back, the message stays in the console
		SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::IdleSpectateHelp));
	}

	void MpLevelHandler::SetSpectateFocus(std::uint32_t actorId)
	{
		_spectateFocusActorId = actorId;

		if (!_isLocalSession) {
			// Zero for none, so it stays a single byte then
			MemoryStream packet(6);
			packet.WriteValue<std::uint8_t>((std::uint8_t)LevelPropertyType::SpectateFocus);
			packet.WriteVariableUint32(actorId == SpectateFreeCamera ? 0 : actorId + 1);
			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelLoaded);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
		}
	}

	void MpLevelHandler::ProcessSpectateFocusCommand(const Peer& peer, StringView arg)
	{
		if (arg.empty()) {
			SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::SpectateFocusUsage));
			return;
		}

		if (StringUtils::lowercase(arg) == "off"_s) {
			// The focus is owned by the main thread, a command of a client arrives on the network thread
			InvokeAsync([this, peer]() {
				if (_spectateFocusActorId == SpectateFreeCamera) {
					SendMessage(peer, UI::MessageLevel::Confirm, "Spectators are not focused on anybody"_s);
					return;
				}
				SetSpectateFocus(SpectateFreeCamera);
				SendMessageToAllPlayers(ServerMessage(ServerMessageType::SpectateFocusEnded));
			});
			return;
		}

		std::int32_t playerIndex = (arg.hasPrefix('#') ? (std::int32_t)stou32(&arg[1], arg.size() - 1) : -1);
		std::uint32_t actorId = SpectateFreeCamera;
		String playerName;
		bool isPlaying = false;
		for (auto& [playerPeer, peerDesc] : _networkManager->GetPeers()) {
			if (peerDesc->Player != nullptr && (playerIndex >= 0 ? (peerDesc->Player->_playerIndex == playerIndex) : (peerDesc->PlayerName == arg))) {
				actorId = (std::uint32_t)peerDesc->Player->_playerIndex;
				playerName = peerDesc->PlayerName;
				isPlaying = (peerDesc->IsSpectating == SpectateMode::None);
				break;
			}
		}

		if (actorId == SpectateFreeCamera) {
			SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::PlayerNotFound));
		} else if (!isPlaying) {
			SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::SpectateFocusNotPlaying, playerName));
		} else {
			InvokeAsync([this, actorId, playerName = Death::move(playerName)]() {
				SetSpectateFocus(actorId);
				SendMessageToAllPlayers(ServerMessage(ServerMessageType::SpectateFocusStarted, playerName));
			});
		}
	}

	bool MpLevelHandler::IsSpectateFocusLocking(const Actors::Player* player) const
	{
		if (_spectateFocusActorId == SpectateFreeCamera) {
			return false;
		}

		// The admins keep their own camera, one of them set the focus. Players of the server are its admins too.
		auto peerDesc = static_cast<const MpPlayer*>(player)->GetPeerDescriptor();
		if (peerDesc == nullptr || peerDesc->IsAdmin() || HasAdminFreeCamera(*peerDesc)) {
			return false;
		}

		Vector2f pos;
		return TryGetSpectatablePlayerPos(_spectateFocusActorId, pos);
	}

	void MpLevelHandler::ShowCharacterSelectLobby()
	{
		if DEATH_UNLIKELY(_inGameLobby == nullptr) {
			return;
		}

		// Open the lobby so the player can pick a (possibly different) character; SetPlayerReady() then (re)joins
		// the game with the selected type instead of treating it as the initial join.
		_changingCharacterInLobby = true;
		auto& serverConfig = _networkManager->GetServerConfiguration();
		_inGameLobby->SetAllowedPlayerTypes(serverConfig.AllowedPlayerTypes);
		std::uint8_t currentTeam = NoPreferredTeam;
		if (auto peerDesc = _networkManager->GetPeerDescriptor(LocalPeer)) {
			currentTeam = peerDesc->Team;
		}
		_inGameLobby->SetTeamInfo(currentTeam);
		_inGameLobby->Show();
	}

	bool MpLevelHandler::OnPeerDisconnected(const Peer& peer, Reason reason)
	{
		if (!_isServer) {
			return false;
		}

		if (auto peerDesc = _networkManager->GetPeerDescriptor(peer)) {
			// Stops everything that still works for the peer, the rest belongs to the main thread
			bool wasAuthenticated = peerDesc->IsAuthenticated.exchange(false);
			InvokeAsync([this, peer, peerDesc = Death::move(peerDesc), reason, wasAuthenticated]() {
				RemovePeer(peer, peerDesc, reason, wasAuthenticated);
			});
		}
		return true;
	}

	void MpLevelHandler::RemovePeer(const Peer& peer, const std::shared_ptr<PeerDescriptor>& peerDesc, Reason reason, bool wasAuthenticated)
	{
		constexpr Vector2f OutOfBounds = Vector2f(-1000000.0f, -1000000.0f);

		auto& antiCheat = peerDesc->AntiCheat;
		if (wasAuthenticated && !antiCheat.Kicked && antiCheat.Suspicion > 0.0f) {
			// Otherwise leaving and joining again would be enough to get rid of it
			float elapsedSecs = (GetAntiCheatTimeMs() - antiCheat.SuspicionUpdatedMs) / 1000.0f;
			_networkManager->RememberSuspicion(*peerDesc, antiCheat.Suspicion - elapsedSecs * PeerDescriptor::SuspicionDecayPerSec, false);
		}

		peerDesc->LevelState = PeerLevelState::Unknown;
		for (std::size_t i = _pendingScriptPackets.size(); i > 0; i--) {
			if (_pendingScriptPackets[i - 1].first() == peer) {
				_pendingScriptPackets.erase(_pendingScriptPackets.begin() + (i - 1));
			}
		}
		if (wasAuthenticated && peerDesc->JoinAnnounced) {
			if (auto* administration = _networkManager->GetAdministration()) {
				administration->OnPeerLeft(*peerDesc);
			}
		}

		// A peer that never authenticated (e.g. kicked for an incompatible version or a wrong password) was
		// never announced as connected and has no name yet, so its leaving is not announced either
		if (wasAuthenticated && peerDesc->JoinAnnounced) {
			// TRANSLATORS: Message in the console in multiplayer, {} is player name, keep \f[...] formatting as it is
			_console->WriteLine(UI::MessageLevel::Info, _f("\f[c:#d0705d]{}\f[/c] disconnected", peerDesc->PlayerName));

			MemoryStream packet(10 + peerDesc->PlayerName.size());
			packet.WriteValue<std::uint8_t>((std::uint8_t)PeerPropertyType::Disconnected);
			packet.WriteVariableUint64(peerDesc->ClientID);
			packet.WriteValue<std::uint8_t>((std::uint8_t)peerDesc->PlayerName.size());
			packet.Write(peerDesc->PlayerName.data(), (std::uint32_t)peerDesc->PlayerName.size());

			_networkManager->SendTo([this](const Peer& otherPeer) {
				auto otherPeerDesc = _networkManager->GetPeerDescriptor(otherPeer);
				return (otherPeerDesc && otherPeerDesc->IsAuthenticated);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PeerSetProperty, packet);
		}

		MpPlayer* player = peerDesc->Player;
		if (player == nullptr) {
			peerDesc->RemotePeer = {};
			CalculatePositionInRound();
			return;
		}

		std::int32_t playerIndex = player->_playerIndex;
		Vector2f pos = player->_pos;

		// Snapshot the player's progression so it can be restored if the peer reconnects within the
		// retention window (NetworkManager keeps the descriptor by unique player ID after disconnect).
		// Call Player::PrepareLevelCarryOver() directly - RemotePlayerOnServer overrides it to return an
		// empty struct, but the server tracks the real score/lives/weapons for it.
		peerDesc->CarryOver = player->Player::PrepareLevelCarryOver();
		peerDesc->HasCarryOver = true;
		if (peerDesc->IsSpectating == SpectateMode::None) {
			peerDesc->CarriedHealth = std::max<std::int32_t>(player->_health, 0);
		}
		// Somebody else has the role meanwhile
		peerDesc->ModeFlags &= ~std::uint8_t((std::uint8_t)PlayerModeFlags::It | (std::uint8_t)PlayerModeFlags::BottomFeeder | (std::uint8_t)PlayerModeFlags::CarriesFlag);
		ClearCarried(*peerDesc);

		for (std::size_t i = 0; i < _players.size(); i++) {
			if (_players[i] == player) {
				_players.eraseUnordered(i);
				break;
			}
		}
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			_scripts->OnPlayerRemoved(player, true);
		}
#endif

		// Move the player out of the bounds to avoid triggering events
		player->_pos = OutOfBounds;
		// ... including everything on the way there, which the swept collision tests would
		// otherwise walk through
		player->ResetPathTracking();
		player->SetState(Actors::ActorState::IsDestroyed, true);

		MemoryStream packet(4);
		packet.WriteVariableUint32(playerIndex);

		_networkManager->SendTo([this](const Peer& otherPeer) {
			auto otherPeerDesc = _networkManager->GetPeerDescriptor(otherPeer);
			return (otherPeerDesc && otherPeerDesc->LevelState >= PeerLevelState::LevelSynchronized);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::DestroyRemoteActor, packet);

		ForgetReplicatedActor((std::uint32_t)playerIndex);

		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (_levelState == LevelState::WaitingForMinPlayers) {
			_waitingForPlayerCount = (std::int32_t)serverConfig.MinPlayerCount - GetNonSpectatePlayerCount();
			SendLevelStateToAllPlayers();
		} else if (_levelState == LevelState::Running) {
			DropAllTreasure(*peerDesc, pos);
		}

		Vector2f checkpointPos = player->_checkpointPos;

		// The actor is destroyed at the end of the frame, so nothing may reach it through the descriptor anymore
		peerDesc->Player = nullptr;
		peerDesc->RemotePeer = {};
		_networkManager->RetainDisconnectedPeer(peerDesc, reason);

		if (_levelState == LevelState::Running) {
			// A player leaving a team mode can unbalance the teams; rebalance if enabled
			if (IsTeamGameMode(serverConfig.GameMode)) {
				RebalanceTeams(false);
			}
			// A player leaving mid-round can satisfy a win condition (last-man-standing elimination, or a team
			// being emptied), which is otherwise only re-checked on kills/laps/captures
			if (_gameMode != nullptr) {
				_gameMode->OnPlayerLeft(*this);
			}
			CheckGameEnds();
		}

		if (IsBossFightActive() && _nextLevelType == ExitType::None) {
			// If a boss is active and the last player left, roll everything back
			bool anyoneAlive = false;
			for (auto* otherPlayer : _players) {
				if (otherPlayer->_health > 0) {
					anyoneAlive = true;
					break;
				}
			}

			if (!anyoneAlive) {
				if (_activeBoss->OnPlayerDied()) {
					_activeBoss = nullptr;
				}

				LimitCameraView(nullptr, checkpointPos, 0, 0);

				LOGI("Rolling back to checkpoint");
				for (auto& [otherPeer, otherPeerDesc] : _networkManager->GetPeers()) {
					if (otherPeerDesc->Player) {
						otherPeerDesc->Player->Respawn(checkpointPos);

						if (otherPeerDesc->RemotePeer) {
							SendPlayerRespawn(*otherPeerDesc, checkpointPos, true);
						}
					}
				}

				RollbackLevelState(false);
			}
		}

		CalculatePositionInRound();
	}

	void MpLevelHandler::DropAllTreasure(PeerDescriptor& peerDesc, Vector2f pos)
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.GameMode != MpGameMode::TreasureHunt && serverConfig.GameMode != MpGameMode::TeamTreasureHunt) {
			return;
		}

		std::uint32_t treasureLost = peerDesc.TreasureCollected;
		peerDesc.TreasureCollected = 0;
		for (std::uint32_t i = 0; i < treasureLost; i++) {
			float dir = (Random().NextBool() ? -1.0f : 1.0f);
			float force = Random().NextFloat(10.0f, 20.0f);
			Vector3f spawnPos = Vector3f(pos.X, pos.Y, MainPlaneZ);
			std::uint8_t spawnParams[Events::EventSpawner::SpawnParamsSize] = { 0, 0x04 };
			auto actor = _eventSpawner.SpawnEvent(EventType::Gem, spawnParams, Actors::ActorState::None, spawnPos.As<std::int32_t>());
			if (actor != nullptr) {
				actor->AddExternalForce(dir * force, force);
				AddActor(actor);
			}
		}

		if (_autoWeightTreasure) {
			SynchronizeGameMode();
		}
	}

	void MpLevelHandler::OnReplacing()
	{
		// Also stops the streaming of assets, whose packets would otherwise mix with those of the next level
		*_ignorePackets = true;

		LevelHandler::OnReplacing();

		// The next level releases the graphics used here, but another thread can still hold this one for a while, so nothing
		// of it can be updated or drawn anymore
		_rootNode->SetParent(nullptr);
		for (auto& viewport : _assignedViewports) {
			if (viewport->_combineRenderer != nullptr) {
				viewport->_combineRenderer->SetParent(nullptr);
			}
		}
		if (_hud != nullptr) {
			_hud->SetParent(nullptr);
		}
		if (_console != nullptr) {
			_console->SetParent(nullptr);
		}
	}

	bool MpLevelHandler::OnPacketReceived(const Peer& peer, std::uint8_t channelId, std::uint8_t packetType, ArrayView<const std::uint8_t> data)
	{
		if DEATH_UNLIKELY(*_ignorePackets) {
			// IRootController is probably going to load a new level in a moment, so ignore all packets now
			return false;
		}

		if (_isServer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			if DEATH_UNLIKELY(peerDesc == nullptr || !peerDesc->IsAuthenticated) {
				// Only a ping and the authentication are accepted before that, NetworkManager handles both
				return true;
			}

			// Everything a client can change belongs to the main thread, the buffer is freed as soon as this returns
			Array<std::uint8_t> buffer{NoInit, data.size()};
			if (!data.empty()) {
				std::memcpy(buffer.data(), data.data(), data.size());
			}
			// The main thread gets to all packets of a frame at once, by its time a slow frame of the server would look like
			// a jump of the player to the anti-cheat
			std::uint64_t receivedMs = GetAntiCheatTimeMs();
			InvokeAsync([this, peer, peerDesc = Death::move(peerDesc), channelId, packetType, receivedMs, buffer = Death::move(buffer)]() {
				// The peer can be gone by now, and its handle can already belong to somebody else
				if (_networkManager->GetPeerDescriptor(peer) == peerDesc) {
					FrameStatistics::ScopedTimer timer("Net packets");
					HandleClientPacket(peer, channelId, packetType, buffer, receivedMs);
				}
			});
			return true;
		}

		if (DelayServerPacket(peer, packetType, data)) {
			return true;
		}
		return HandleServerPacket(peer, packetType, data, 0, false);
	}

	bool MpLevelHandler::HandleServerPacket(const Peer& peer, std::uint8_t packetType, ArrayView<const std::uint8_t> data, std::int64_t sentTime, bool isDelayed)
	{
		switch ((ServerPacketType)packetType) {
			case ServerPacketType::Rpc: return HandleServerPacketRpc(peer, data);
			case ServerPacketType::PeerSetProperty: return HandleServerPacketPeerSetProperty(peer, data);
			case ServerPacketType::LoadLevel: return HandleServerPacketLoadLevel(peer, data);
			case ServerPacketType::LevelSetProperty: return HandleServerPacketLevelSetProperty(peer, data);
			case ServerPacketType::ShowInGameLobby: return HandleServerPacketShowInGameLobby(peer, data);
			case ServerPacketType::FadeOut: return HandleServerPacketFadeOut(peer, data);
			case ServerPacketType::PlaySfx: return HandleServerPacketPlaySfx(peer, data);
			case ServerPacketType::PlayCommonSfx: return HandleServerPacketPlayCommonSfx(peer, data);
			case ServerPacketType::ServerMessage: return HandleServerPacketServerMessage(peer, data);
			case ServerPacketType::ChatMessage: return HandleServerPacketChatMessage(peer, data);
			case ServerPacketType::ScriptPacket: return HandleServerPacketScriptPacket(peer, data);
			case ServerPacketType::SyncTileMap: return HandleServerPacketSyncTileMap(peer, data);
			case ServerPacketType::SetTrigger: return HandleServerPacketSetTrigger(peer, data);
			case ServerPacketType::AdvanceTileAnimation: return HandleServerPacketAdvanceTileAnimation(peer, data);
			case ServerPacketType::CreateDebris: return HandleServerPacketCreateDebris(peer, data);
			case ServerPacketType::CreateEffect: return HandleServerPacketCreateEffect(peer, data);
			case ServerPacketType::PlayScriptEffect: return HandleServerPacketPlayScriptEffect(peer, data);
			case ServerPacketType::StopSfx: return HandleServerPacketStopSfx(peer, data);
			case ServerPacketType::CreateControllablePlayer: return HandleServerPacketCreateControllablePlayer(peer, data);
			case ServerPacketType::CreateRemoteActor: return HandleServerPacketCreateRemoteActor(peer, data);
			case ServerPacketType::CreateMirroredActor: return HandleServerPacketCreateMirroredActor(peer, data);
			case ServerPacketType::DestroyRemoteActor: return HandleServerPacketDestroyRemoteActor(peer, data);
			case ServerPacketType::UpdateAllActors: return HandleServerPacketUpdateAllActors(peer, data, sentTime, isDelayed);
			case ServerPacketType::ChangeRemoteActorMetadata: return HandleServerPacketChangeRemoteActorMetadata(peer, data);
			case ServerPacketType::MarkRemoteActorAsPlayer: return HandleServerPacketMarkRemoteActorAsPlayer(peer, data);
			case ServerPacketType::UpdatePositionsInRound: return HandleServerPacketUpdatePositionsInRound(peer, data);
			case ServerPacketType::SyncMinimapTrack: return HandleServerPacketSyncMinimapTrack(peer, data);
			case ServerPacketType::SyncTeamScores: return HandleServerPacketSyncTeamScores(peer, data);
			case ServerPacketType::SyncScoreboard: return HandleServerPacketSyncScoreboard(peer, data);
			case ServerPacketType::SyncRoundResults: return HandleServerPacketSyncRoundResults(peer, data);
			case ServerPacketType::SyncGameModeObjects: return HandleServerPacketSyncGameModeObjects(peer, data);
			case ServerPacketType::UpdateObjectDraws: return HandleServerPacketUpdateObjectDraws(peer, data);
			case ServerPacketType::PlayerSetProperty: return HandleServerPacketPlayerSetProperty(peer, data);
			case ServerPacketType::PlayerResetProperties: return HandleServerPacketPlayerResetProperties(peer, data);
			case ServerPacketType::PlayerRespawn: return HandleServerPacketPlayerRespawn(peer, data);
			case ServerPacketType::PlayerMoveInstantly: return HandleServerPacketPlayerMoveInstantly(peer, data);
			case ServerPacketType::PlayerEmitWeaponFlare: return HandleServerPacketPlayerEmitWeaponFlare(peer, data);
			case ServerPacketType::PlayerChangeWeapon: return HandleServerPacketPlayerChangeWeapon(peer, data);
			case ServerPacketType::PlayerTakeDamage: return HandleServerPacketPlayerTakeDamage(peer, data);
			case ServerPacketType::PlayerPush: return HandleServerPacketPlayerPush(peer, data);
			case ServerPacketType::PlayerActivateSpring: return HandleServerPacketPlayerActivateSpring(peer, data);
			case ServerPacketType::PlayerWarpIn: return HandleServerPacketPlayerWarpIn(peer, data);
			case ServerPacketType::PlayerApplyScriptChanges: return HandleServerPacketPlayerApplyScriptChanges(peer, data);
			case ServerPacketType::PlayerScriptedFire: return HandleServerPacketPlayerScriptedFire(peer, data);
			case ServerPacketType::PlayerStopScriptedBullet: return HandleServerPacketPlayerStopScriptedBullet(peer, data);
		}

		return false;
	}

	bool MpLevelHandler::DelayServerPacket(const Peer& peer, std::uint8_t packetType, ArrayView<const std::uint8_t> data)
	{
		bool isDelayed = _delaysPackets.load(std::memory_order_relaxed);
		if (!isDelayed) {
			std::unique_lock lock(_delayedPacketsLock);
			if (_delayedPackets.empty() && !_isHandlingDelayedPacket) {
				return false;
			}
		}

		// Also after spectating ends, until all of them are handled, so they stay in order and on one thread at a time
		DelayedPacket packet;
		packet.Sender = peer;
		packet.DueTime = StateInterpolationBuffer::Now() + (isDelayed ? StateInterpolationBuffer::ServerDelay : 0);
		packet.SentTime = (isDelayed && packetType == (std::uint8_t)ServerPacketType::UpdateAllActors ? TakeSpectatedPositions(data) : 0);
		packet.Data = Array<std::uint8_t>{NoInit, data.size()};
		if (!data.empty()) {
			std::memcpy(packet.Data.data(), data.data(), data.size());
		}
		packet.Type = packetType;
		packet.IsDelayed = isDelayed;

		std::unique_lock lock(_delayedPacketsLock);
		_delayedPackets.push_back(Death::move(packet));
		return true;
	}

	void MpLevelHandler::HandleDelayedPackets()
	{
		// Without spectating, nothing waits anymore
		bool waits = _delaysPackets.load(std::memory_order_relaxed);
		std::int64_t now = StateInterpolationBuffer::Now();
		SmallVector<DelayedPacket, 0> packets;
		{
			// Taken at once, there can be thousands of them. Those that come meanwhile are left for the next frame
			std::unique_lock lock(_delayedPacketsLock);
			std::size_t count = 0;
			while (count < _delayedPackets.size() && (!waits || _delayedPackets[count].DueTime <= now)) {
				count++;
			}
			if (count == 0) {
				return;
			}
			packets.reserve(count);
			for (std::size_t i = 0; i < count; i++) {
				packets.push_back(Death::move(_delayedPackets[i]));
			}
			_delayedPackets.erase(_delayedPackets.begin(), _delayedPackets.begin() + count);
			_isHandlingDelayedPacket = true;
		}

		for (const DelayedPacket& packet : packets) {
			if (!*_ignorePackets) {
				HandleServerPacket(packet.Sender, packet.Type, packet.Data, packet.SentTime, packet.IsDelayed);
			}
		}

		std::unique_lock lock(_delayedPacketsLock);
		_isHandlingDelayedPacket = false;
	}

	void MpLevelHandler::HandleDelayedActors()
	{
		std::int64_t now = StateInterpolationBuffer::Now();
		std::size_t count = 0;
		while (count < _delayedActors.size() && (!_delaysPackets || _delayedActors[count].DueTime <= now)) {
			const DelayedActor& delayedActor = _delayedActors[count++];
			if (delayedActor.IsDestroyed) {
				delayedActor.Actor->SetState(Actors::ActorState::IsDestroyed, true);
			} else {
				AddActor(delayedActor.Actor);
			}
		}
		_delayedActors.erase(_delayedActors.begin(), _delayedActors.begin() + count);
	}

	std::int64_t MpLevelHandler::TakeSpectatedPositions(ArrayView<const std::uint8_t> data)
	{
		MemoryStream packetCompressed(data);
		DeflateStream packet(packetCompressed);
		std::uint32_t update = packet.ReadVariableUint32();
		/*std::uint64_t elapsedFrames =*/ packet.ReadVariableUint64();
		std::int64_t sentTime = _serverClock.ToLocal((std::int64_t)packet.ReadVariableUint64(), StateInterpolationBuffer::Now());
		std::uint32_t actorCount = packet.ReadVariableUint32();
		if (_lastSpectatedUpdate >= update && (actorCount & 1) == 0) {
			return sentTime;
		}
		_lastSpectatedUpdate = update;

		struct SpectatedPosition {
			std::uint32_t ActorID;
			Vector2f Pos;
			bool IsWarped;
		};
		SmallVector<SpectatedPosition, 0> positions;
		SmallVector<LightEmitter, MaxRemotedLights> lights;
		for (std::uint32_t i = 0; i < std::min(actorCount >> 1, MaxUpdatedActorCount); i++) {
			std::uint32_t actorId;
			PendingActorUpdate actorUpdate;
			if (!ReadActorUpdate(packet, actorId, actorUpdate, lights)) {
				break;
			}
			if (actorUpdate.HasPosition) {
				positions.push_back({ actorId, actorUpdate.Pos, (actorUpdate.Flags & 0x40) != 0 });
			}
		}

		// Which of them are players is known only to the main thread
		InvokeAsync([this, positions = Death::move(positions), sentTime]() {
			std::unique_lock lock(_lock);
			for (const SpectatedPosition& position : positions) {
				auto it = (_playerNames.contains(position.ActorID) ? _remoteActors.find(position.ActorID) : _remoteActors.end());
				if (it == _remoteActors.end()) {
					continue;
				}
				if (auto* remoteActor = runtime_cast<Actors::Multiplayer::RemoteActor>(it->second.get())) {
					if (position.IsWarped) {
						remoteActor->WarpPositionWithServer(position.Pos, sentTime);
					} else {
						remoteActor->SyncPositionWithServer(position.Pos, sentTime);
					}
				}
			}
		});
		return sentTime;
	}

	bool MpLevelHandler::HandleClientPacket(const Peer& peer, std::uint8_t channelId, std::uint8_t packetType, ArrayView<const std::uint8_t> data, std::uint64_t receivedMs)
	{
		// Far above what any client sends, CheckPacketRate() limits only all packets together
		constexpr float MaxRequestsAtOnce = 20.0f, RequestsPerSec = 4.0f;
		constexpr float MaxUpdatesAtOnce = 180.0f, UpdatesPerSec = 90.0f;

		if (auto peerDesc = _networkManager->GetPeerDescriptor(peer)) {
			bool isAllowed = true;
			switch ((ClientPacketType)packetType) {
				case ClientPacketType::ValidateAssetsResponse:
				case ClientPacketType::LevelReady:
				case ClientPacketType::PlayerReady:
				case ClientPacketType::PlayerChangeCharacter:
				case ClientPacketType::PlayerChangeTeamRequest:
				case ClientPacketType::PlayerSpectateRequest:
					isAllowed = peerDesc->RequestBudget.TryTake(MaxRequestsAtOnce, RequestsPerSec, receivedMs);
					break;
				case ClientPacketType::PlayerUpdate:
					isAllowed = peerDesc->UpdateBudget.TryTake(MaxUpdatesAtOnce, UpdatesPerSec, receivedMs);
					break;
				default: break;
			}
			if DEATH_UNLIKELY(!isAllowed) {
				LOGD("[MP] Dropped packet type {} [{}] - Too many of them", packetType, peer);
				return true;
			}
		}

		switch ((ClientPacketType)packetType) {
			case ClientPacketType::Auth: return HandleClientPacketAuth(peer, data);
			case ClientPacketType::LevelReady: return HandleClientPacketLevelReady(peer, data);
			case ClientPacketType::ChatMessage: return HandleClientPacketChatMessage(peer, data);
			case ClientPacketType::AdminRequest: {
				if (auto* administration = _networkManager->GetAdministration()) {
					administration->HandleRequest(peer, data);
				}
				return true;
			}
			case ClientPacketType::ScriptPacket: return HandleClientPacketScriptPacket(peer, data);
			case ClientPacketType::ValidateAssetsResponse: return HandleClientPacketValidateAssetsResponse(peer, data);
			case ClientPacketType::PlayerReady: return HandleClientPacketPlayerReady(peer, data);
			case ClientPacketType::ForceResyncActors: return HandleClientPacketForceResyncActors(peer, data);
			case ClientPacketType::PlayerUpdate: return HandleClientPacketPlayerUpdate(peer, data, receivedMs);
			case ClientPacketType::PlayerKeyPress: return HandleClientPacketPlayerKeyPress(peer, channelId, data, receivedMs);
			case ClientPacketType::PlayerChangeWeaponRequest: return HandleClientPacketPlayerChangeWeaponRequest(peer, data);
			case ClientPacketType::PlayerSpectateRequest: return HandleClientPacketPlayerSpectateRequest(peer, data);
			case ClientPacketType::PlayerChangeCharacter: return HandleClientPacketPlayerChangeCharacter(peer, data);
			case ClientPacketType::PlayerChangeTeamRequest: return HandleClientPacketPlayerChangeTeamRequest(peer, data);
			case ClientPacketType::PlayerAckWarped: return HandleClientPacketPlayerAckWarped(peer, data);
			case ClientPacketType::PlayerScriptedFire: return HandleClientPacketPlayerScriptedFire(peer, data);
			case ClientPacketType::PlayerScriptedHit: return HandleClientPacketPlayerScriptedHit(peer, data);
			case ClientPacketType::PlayerScriptState: return HandleClientPacketPlayerScriptState(peer, data);
		}

		LOGD("[MP] Unexpected packet type {} [{}]", packetType, peer);
		return false;
	}

	bool MpLevelHandler::HandleClientPacketAuth(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		if (auto peerDesc = _networkManager->GetPeerDescriptor(peer)) {
			BeginPeerJoin(peer, *peerDesc);
		}
		return true;
	}

	void MpLevelHandler::ReplaceLostConnection(const Peer& peer, PeerDescriptor& peerDesc)
	{
		auto lostPeerDesc = _networkManager->FindLostConnection(peer, peerDesc.UniquePlayerID);
		if (lostPeerDesc == nullptr) {
			return;
		}

		Peer lostPeer = lostPeerDesc->RemotePeer;
		LOGI("Peer \"{}\" [{}] replaces its lost connection [{}]", peerDesc.PlayerName, peer, lostPeer);
		if (lostPeerDesc->IsAuthenticated.exchange(false)) {
			// The same as if it has just timed out, so the progression is kept
			RemovePeer(lostPeer, lostPeerDesc, Reason::ConnectionLost, true);
			_networkManager->RestoreProgression(peer, peerDesc);
			lostPeerDesc->HasCarryOver = false;

			// The new peer authenticated before the suspicion of the lost one was remembered
			const auto& lostAntiCheat = lostPeerDesc->AntiCheat;
			if (lostAntiCheat.Suspicion > peerDesc.AntiCheat.Suspicion) {
				peerDesc.AntiCheat.Suspicion = lostAntiCheat.Suspicion;
				peerDesc.AntiCheat.SuspicionUpdatedMs = lostAntiCheat.SuspicionUpdatedMs;
				peerDesc.AntiCheat.IncidentStartMs = lostAntiCheat.IncidentStartMs;
				peerDesc.AntiCheat.IncidentViolations = lostAntiCheat.IncidentViolations;
			}
		}
		_networkManager->Kick(lostPeer, Reason::ConnectionLost);
	}

	void MpLevelHandler::BeginPeerJoin(const Peer& peer, PeerDescriptor& peerDesc)
	{
		if (peerDesc.JoinAnnounced) {
			// It authenticated while the level was loading and it was already picked up when the level was ready
			return;
		}

		peerDesc.JoinAnnounced = true;
		ReplaceLostConnection(peer, peerDesc);
		if (auto* administration = _networkManager->GetAdministration()) {
			administration->OnPeerJoined(peer, peerDesc);
		}
		peerDesc.LevelState = PeerLevelState::ValidatingAssets;

		// TRANSLATORS: Message in the console in multiplayer, {} is player name, keep \f[...] formatting as it is
		_console->WriteLine(UI::MessageLevel::Info, _f("\f[c:#d0705d]{}\f[/c] connected", peerDesc.PlayerName));

		if (auto webhook = _networkManager->GetWebhook()) {
			auto& serverConfig = _networkManager->GetServerConfiguration();
			webhook->OnPlayerConnected(peerDesc.PlayerName, _networkManager->GetPeerCount(), serverConfig.MaxPlayerCount);
		}

		MemoryStream packet(10 + peerDesc.PlayerName.size());
		packet.WriteValue<std::uint8_t>((std::uint8_t)PeerPropertyType::Connected);
		packet.WriteVariableUint64(peerDesc.ClientID);
		packet.WriteValue<std::uint8_t>((std::uint8_t)peerDesc.PlayerName.size());
		packet.Write(peerDesc.PlayerName.data(), (std::uint32_t)peerDesc.PlayerName.size());

		_networkManager->SendTo([this, self = peer](const Peer& peer) {
			if (peer == self) {
				return false;
			}
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->IsAuthenticated);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PeerSetProperty, packet);

		if (_levelState != LevelState::InitialUpdatePending) {
			MemoryStream packetAssets;
			InitializeValidateAssetsPacket(packetAssets);
			_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::ValidateAssets, packetAssets);
		}
	}

	bool MpLevelHandler::HandleClientPacketLevelReady(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint8_t flags = packet.ReadValue<std::uint8_t>();
		std::uint32_t levelNumber = packet.ReadVariableUint32();

		LOGD("[MP] ClientPacketType::LevelReady [{}] - flags: 0x{:.2x}, levelNumber: {}", peer, flags, levelNumber);

		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || peerDesc->LevelState < PeerLevelState::StreamingMissingAssets) {
			// Sent for the previous level, or by a client that skipped the validation of assets
			LOGW("[MP] ClientPacketType::LevelReady [{}] - Invalid state", peer);
			return true;
		}
		if (levelNumber != _levelNumber) {
			// It was still loading the previous level when the level changed, the right one comes after it
			LOGI("[MP] ClientPacketType::LevelReady [{}] - Another level", peer);
			return true;
		}

		peerDesc->EnableLedgeClimb = ((flags & 0x02) != 0);
		if (peerDesc->LevelState >= PeerLevelState::LevelLoaded) {
			return true;
		}
		peerDesc->LevelState = PeerLevelState::LevelLoaded;

		// The boss health is only broadcasted when it changes, which this peer just missed - invalidate the
		// last-sent value so the next frame resends it (and the peer can show the bar for a boss already
		// being fought). Rebroadcasting to everyone is harmless, the packet is a few bytes.
		_activeBossHealth = -1;

		// The peer learns its own number in every level, level scripts use it
		MemoryStream packetId(14);
		packetId.WriteValue<std::uint8_t>((std::uint8_t)PeerPropertyType::ClientID);
		packetId.WriteVariableUint64(peerDesc->ClientID);
		packetId.WriteVariableUint32(peerDesc->ClientID);
		_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PeerSetProperty, packetId);

		// What the script answered it meanwhile, see SendScriptPacket()
		for (std::size_t i = 0; i < _pendingScriptPackets.size(); ) {
			if (_pendingScriptPackets[i].first() == peer) {
				_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::ScriptPacket, _pendingScriptPackets[i].second());
				_pendingScriptPackets.erase(_pendingScriptPackets.begin() + i);
			} else {
				i++;
			}
		}

		if (peerDesc->PreferredPlayerType == PlayerType::None) {
			auto& serverConfig = _networkManager->GetServerConfiguration();

			// Show in-game lobby only to newly connected players
			std::uint8_t flags = 0x01 | 0x02 | 0x04; // Set Visibility | Show | SetWelcomeMessage
			std::uint8_t allowedCharacters = serverConfig.AllowedPlayerTypes;

			StringView welcomeMessage = GetWelcomeMessageForClients();

			MemoryStream packet(6 + welcomeMessage.size());
			packet.WriteValue<std::uint8_t>(flags);
			packet.WriteValue<std::uint8_t>(allowedCharacters);
			packet.WriteVariableUint32((std::uint32_t)welcomeMessage.size());
			packet.Write(welcomeMessage.data(), (std::int64_t)welcomeMessage.size());

			_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::ShowInGameLobby, packet);
		}
		return true;
	}

	bool MpLevelHandler::HandleClientPacketChatMessage(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		// The limit of the message a client accepts includes the name of the player and its formatting
		constexpr std::uint32_t MaxLineLength = 1024 - 128;
		constexpr float MaxLinesAtOnce = 6.0f;
		constexpr float LinesPerSec = 1.0f;

		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();

		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || peerDesc->Player == nullptr || peerDesc->Player->_playerIndex != playerIndex) {
			LOGD("[MP] ClientPacketType::ChatMessage [{}] - Invalid playerIndex ({})", peer, playerIndex);
			return true;
		}

		/*std::uint8_t reserved =*/ packet.ReadValue<std::uint8_t>();

		std::uint32_t lineLength = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(lineLength == 0 || lineLength > MaxLineLength || std::int64_t(lineLength) > packet.GetSize() - packet.GetPosition()) {
			LOGD("[MP] ClientPacketType::ChatMessage [{}] - Length out of bounds ({})", peer, lineLength);
			return true;
		}

		// A few messages at once are fine, then one per second, everybody else would get all of them
		if DEATH_UNLIKELY(!peerDesc->ChatBudget.TryTake(MaxLinesAtOnce, LinesPerSec, GetAntiCheatTimeMs())) {
			LOGD("[MP] ClientPacketType::ChatMessage [{}] - Too many messages", peer);
			return true;
		}

		String line{NoInit, lineLength};
		packet.Read(line.data(), lineLength);
		line = NetworkManager::SanitizeText(line);
		if (line.empty()) {
			return true;
		}

		if (!line.hasPrefix('/') || line.hasPrefix("/vote "_s)) {
			if (auto* administration = _networkManager->GetAdministration()) {
				if (const AccessEntry* mute = administration->FindMute(ServerAdministration::GetPlayerId(*peerDesc))) {
					String timeLeft = (mute->Until.IsValid() ? DurationToString(mute->Until - DateTime::UtcNow()) : String());
					SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::ChatMuted, timeLeft, mute->Reason));
					return true;
				}
			}
		}

		if (line.hasPrefix('/')) {
			SendMessage(peer, UI::MessageLevel::Echo, line);
			ProcessCommand(peer, line, peerDesc->Rights);
			return true;
		}

		if (ApplyCheat(line, {})) {
			// Cheats are applied here on the server, because most of their effects (ammo, lives, score) are
			// server-authoritative and only synchronized down to the owning client afterwards
			SendMessage(peer, UI::MessageLevel::Echo, line);
			if (IsCheatingAllowed(peerDesc->Player)) {
				// The cheat affects only the player that invoked it
				Actors::Player* targets[] = { peerDesc->Player };
				_cheatsUsed = true;
				ApplyCheat(line, targets);
			} else {
				SendMessage(peer, UI::MessageLevel::Error, ServerMessage(ServerMessageType::CheatsNotAllowed));
			}
			return true;
		}

		String prefixedMessage;
		if (peerDesc->IsAdmin()) {
			prefixedMessage = "\f[c:#907060]"_s + peerDesc->PlayerName + ":\f[/c] "_s + line;
		} else {
			prefixedMessage = "\f[c:#709060]"_s + peerDesc->PlayerName + ":\f[/c] "_s + line;
		}

		MemoryStream packetOut(17 + prefixedMessage.size());
		packetOut.WriteVariableUint32(playerIndex);
		packetOut.WriteValue<std::uint8_t>((std::uint8_t)UI::MessageLevel::Chat);
		packetOut.WriteVariableUint32((std::uint32_t)prefixedMessage.size());
		packetOut.Write(prefixedMessage.data(), (std::uint32_t)prefixedMessage.size());
		packetOut.WriteVariableUint32((std::uint32_t)(prefixedMessage.size() - line.size()));
		packetOut.WriteVariableUint32((std::uint32_t)peerDesc->ClientID);

		_networkManager->SendTo([this](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState != PeerLevelState::Unknown);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::ChatMessage, packetOut);

		if (auto webhook = _networkManager->GetWebhook()) {
			webhook->OnChatMessage(peerDesc->PlayerName, line, peerDesc->IsAdmin());
		}

		_console->WriteLine(UI::MessageLevel::Chat, Death::move(prefixedMessage));
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			_scripts->OnChat(std::int32_t(peerDesc->ClientID), line);
		}
#endif
		return true;
	}

	bool MpLevelHandler::HandleClientPacketValidateAssetsResponse(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || peerDesc->LevelState != PeerLevelState::ValidatingAssets) {
			// Packet received when the peer is in different state
			LOGW("[MP] ClientPacketType::ValidateAssetsResponse [{}] - Invalid state ({})", peer,
				peerDesc != nullptr ? peerDesc->LevelState : PeerLevelState::Unknown);
			return true;
		}

		peerDesc->LevelState = PeerLevelState::StreamingMissingAssets;

		bool success = true, isOutdated = false;
		SmallVector<RequiredAsset*> missingAssets;

		MemoryStream packet(data);
		std::uint32_t assetCount = packet.ReadVariableUint32();

		LOGD("[MP] ClientPacketType::ValidateAssetsResponse [{}] - {}/{} assets", peer, assetCount, _requiredAssets.size());

		if DEATH_LIKELY(assetCount == _requiredAssets.size()) {
			for (std::uint32_t i = 0; i < assetCount; i++) {
				AssetType type = (AssetType)packet.ReadValue<std::uint8_t>();
				std::uint32_t pathLength = packet.ReadVariableUint32();
				if DEATH_UNLIKELY(pathLength > 512) {
					// Refuse an implausibly long (attacker-controlled) path before allocating a buffer for it
					success = false;
					break;
				}
				String path{NoInit, pathLength};
				if DEATH_UNLIKELY(packet.Read(path.data(), pathLength) != std::int64_t(pathLength)) {
					success = false;
					break;
				}
				std::int64_t size = packet.ReadVariableInt64();
				std::uint32_t crc32 = packet.ReadValueAsLE<std::uint32_t>();

				bool found = false;
				for (std::size_t j = 0; j < _requiredAssets.size(); j++) {
					if (type == _requiredAssets[j].Type && path == _requiredAssets[j].Path) {
						found = true;
						if (std::find(missingAssets.begin(), missingAssets.end(), &_requiredAssets[j]) != missingAssets.end()) {
							// Each one only once, a repeated one would be streamed again
							success = false;
						} else if (size != _requiredAssets[j].Size || crc32 != _requiredAssets[j].Crc32) {
							LOGD("[MP] ClientPacketType::ValidateAssetsResponse [{}] - \"{}\":{:.8x} is missing",
								peer, _requiredAssets[j].Path, _requiredAssets[j].Crc32);
							missingAssets.push_back(&_requiredAssets[j]);
						}
						break;
					}
				}

				// This asset wasn't requested
				isOutdated |= !found;
			}
		} else {
			isOutdated = true;
		}

		if DEATH_UNLIKELY(!success) {
			// Peer response is corrupted
			LOGW("[MP] ClientPacketType::ValidateAssetsResponse [{}] - Malformed packet", peer);
			_networkManager->Kick(peer, Reason::InvalidParameter);
			return true;
		}

		if (isOutdated) {
			// The answer to the previous level was still on its way when the level changed, the right one comes after it
			LOGI("[MP] ClientPacketType::ValidateAssetsResponse [{}] - Assets of another level", peer);
			peerDesc->LevelState = PeerLevelState::ValidatingAssets;
			return true;
		}

		LOGI("[MP] ClientPacketType::ValidateAssetsResponse [{}] - {} missing assets", peer, missingAssets.size());

		// Whether the client runs level scripts, a client without them only spectates a level with a script
		std::uint8_t clientFlags = (packet.GetPosition() < packet.GetSize() ? packet.ReadValue<std::uint8_t>() : 0);
		peerDesc->ScriptsDisabled = ((clientFlags & 0x01) != 0);
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.KickPlayersWithoutScripts && IsScriptMissingFor(*peerDesc)) {
			LOGI("[MP] ClientPacketType::ValidateAssetsResponse [{}] - Level scripts are disabled", peer);
			_networkManager->Kick(peer, Reason::ScriptsNotAllowed);
			return true;
		}

		if (missingAssets.empty()) {
			// All assets are already ready
			MemoryStream packet;
			InitializeLoadLevelPacket(packet);
			_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LoadLevel, packet);
			return true;
		}

		if (!serverConfig.AllowAssetStreaming) {
			// Server doesn't allow downloads, kick the client instead
			_networkManager->Kick(peer, Reason::AssetStreamingNotAllowed);
			return true;
		}

		SmallVector<RequiredAsset, 0> assets;
		assets.reserve(missingAssets.size());
		for (const RequiredAsset* asset : missingAssets) {
			assets.push_back(*asset);
		}

		// The level can be gone before everything is sent, so only the callback at the end can use it
		auto streamAssets = [this, root = _root, reference = weak_from_this(), networkManager = _networkManager, ignorePackets = _ignorePackets,
			peer, peerDesc = Death::move(peerDesc), assets = Death::move(assets)]() mutable {
			LOGI("Started streaming {} assets to peer \"{}\" [{}]", assets.size(), peerDesc->PlayerName, peer);
			TimeStamp begin = TimeStamp::Now();

			// Stop streaming if peer disconnects, handler has changed or the server stops
			auto shouldStop = [&peerDesc, &ignorePackets, networkManager]() {
				return (!peerDesc->IsAuthenticated || *ignorePackets || networkManager->GetState() != NetworkState::Listening);
			};

			for (const RequiredAsset& asset : assets) {
				if (shouldStop()) {
					break;
				}

				MemoryStream packetBegin(14 + asset.Path.size());
				packetBegin.WriteValue<std::uint8_t>(1);	// Begin
				packetBegin.WriteValue<std::uint8_t>((std::uint8_t)asset.Type);
				packetBegin.WriteVariableUint32((std::uint32_t)asset.Path.size());
				packetBegin.Write(asset.Path.data(), (std::int64_t)asset.Path.size());
				packetBegin.WriteVariableInt64(asset.Size);
				networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::StreamAsset, packetBegin);

				auto s = fs::Open(asset.FullPath, FileAccess::Read);
				if (s->IsValid()) {
					char buffer[8192];
					while (true) {
						if DEATH_UNLIKELY(shouldStop()) {
							break;
						}

#if defined(WITH_THREADS)
						// Paced by what the peer already has, otherwise all the files would wait for it in memory
						constexpr std::size_t MaxUndeliveredBytes = 1024 * 1024;
						if (networkManager->GetUndeliveredBytes(peer) > MaxUndeliveredBytes) {
							Thread::Sleep(5);
							continue;
						}
#endif

						std::int64_t bytesRead = s->Read(buffer, sizeof(buffer));
						if (bytesRead <= 0) {
							break;
						}

						MemoryStream packetChunk(9 + bytesRead);
						packetChunk.WriteValue<std::uint8_t>(2);	// Chunk
						packetChunk.WriteVariableInt64(bytesRead);
						packetChunk.Write(buffer, bytesRead);
						networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::StreamAsset, packetChunk);
					}
				}

				MemoryStream packetEnd(1);
				packetEnd.WriteValue<std::uint8_t>(3);	// End
				networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::StreamAsset, packetEnd);
			}

			if (shouldStop()) {
				LOGI("Stopped streaming assets to peer \"{}\" [{}] after {:.1f} ms", peerDesc->PlayerName, peer, begin.GetMillisecondsSince());
				return;
			}

			LOGI("Finished streaming {} assets to peer \"{}\" [{}] - took {:.1f} ms",
				assets.size(), peerDesc->PlayerName, peer, begin.GetMillisecondsSince());
			root->InvokeAsync(reference, [this, peer, peerDesc = Death::move(peerDesc)]() {
				if (peerDesc->IsAuthenticated && !*_ignorePackets) {
					MemoryStream packet;
					InitializeLoadLevelPacket(packet);
					_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LoadLevel, packet);
				}
			});
		};

#if defined(WITH_THREADS)
		Thread streamingThread(Death::move(streamAssets));
		if DEATH_UNLIKELY(!streamingThread) {
			LOGE("Failed to stream assets to peer [{}], because a thread cannot be created", peer);
			_networkManager->Kick(peer, Reason::AssetStreamingNotAllowed);
			return true;
		}
		_networkManager->AddThread(Death::move(streamingThread));
#else
		streamAssets();
#endif

		return true;
	}

	bool MpLevelHandler::HandleClientPacketPlayerReady(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		PlayerType preferredPlayerType = (PlayerType)packet.ReadValue<std::uint8_t>();
		std::uint8_t preferredTeam = packet.ReadValue<std::uint8_t>();

		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || (peerDesc->LevelState != PeerLevelState::LevelLoaded && peerDesc->LevelState != PeerLevelState::LevelSynchronized)) {
			LOGW("[MP] ClientPacketType::PlayerReady [{}] - Invalid state", peer);
			return true;
		}

		if DEATH_UNLIKELY(preferredPlayerType != PlayerType::Jazz && preferredPlayerType != PlayerType::Spaz && preferredPlayerType != PlayerType::Lori) {
			LOGW("[MP] ClientPacketType::PlayerReady [{}] - Invalid preferred player type", peer);
			return true;
		}

		// The client offers only the allowed ones, but the configuration can change while the lobby is open
		std::uint8_t allowedPlayerTypes = _networkManager->GetServerConfiguration().AllowedPlayerTypes;
		if DEATH_UNLIKELY((allowedPlayerTypes & (1 << ((std::int32_t)preferredPlayerType - (std::int32_t)PlayerType::Jazz))) == 0) {
			LOGW("[MP] ClientPacketType::PlayerReady [{}] - Player type {} not allowed", peer, preferredPlayerType);
			preferredPlayerType = ((allowedPlayerTypes & 0x01) || !(allowedPlayerTypes & 0x06) ? PlayerType::Jazz
				: ((allowedPlayerTypes & 0x02) ? PlayerType::Spaz : PlayerType::Lori));
		}

		peerDesc->PreferredPlayerType = preferredPlayerType;
		peerDesc->IdleElapsedFrames = 0.0f;
		// Honor the requested team unless it was forced by the server (admin/rebalance); ResolveTeam()
		// applies it (balanced) when the player is spawned in ApplyGameModeToPlayer()
		if (!peerDesc->TeamLocked) {
			peerDesc->PreferredTeam = preferredTeam;
		}

		LOGI("[MP] ClientPacketType::PlayerReady [{}] - name: \"{}\", type: {}, team: {}", peer, peerDesc->PlayerName, preferredPlayerType, preferredTeam);

		if (peerDesc->LevelState == PeerLevelState::LevelSynchronized) {
			peerDesc->LevelState = PeerLevelState::PlayerReady;
		}
		return true;
	}

	bool MpLevelHandler::HandleClientPacketForceResyncActors(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		LOGD("[MP] ClientPacketType::ForceResyncActors [{}] - update: {}", peer, _lastUpdated);
		for (const auto& otherPeer : _forceResyncPeers) {
			if (otherPeer == peer) {
				return true;
			}
		}
		_forceResyncPeers.push_back(peer);
		return true;
	}

	void MpLevelHandler::WriteScriptInputs(MemoryStream& packet) const
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts == nullptr) {
			return;
		}

		std::int32_t lastTick = std::max<std::int32_t>(_scripts->GetNextTick() - 1, 0);
		// The last change is always there, so it's known what is held
		std::size_t first = _scriptKeyChanges.size();
		while (first > 0 && (first == _scriptKeyChanges.size() || lastTick - _scriptKeyChanges[first].first < ScriptInputsTicks)) {
			first--;
		}
		packet.WriteVariableUint32((std::uint32_t)lastTick);
		packet.WriteValue<std::uint8_t>((std::uint8_t)(_scriptKeyChanges.size() - first));
		for (std::size_t i = first; i < _scriptKeyChanges.size(); i++) {
			packet.WriteVariableInt32(lastTick - _scriptKeyChanges[i].first);
			packet.WriteVariableUint32(_scriptKeyChanges[i].second);
		}
#endif
	}

	bool MpLevelHandler::HandleClientPacketPlayerUpdate(const Peer& peer, ArrayView<const std::uint8_t> data, std::uint64_t serverNowMs)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		std::uint64_t now = packet.ReadVariableUint64();
		float posX = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
		float posY = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
		float speedX = packet.ReadValueAsLE<std::int16_t>() / 512.0f;
		float speedY = packet.ReadValueAsLE<std::int16_t>() / 512.0f;
		RemotePlayerOnServer::PlayerFlags flags = (RemotePlayerOnServer::PlayerFlags)packet.ReadVariableUint32();

		// TODO: Special move

		// See WriteScriptInputs()
		std::int32_t scriptTick = -1;
		SmallVector<std::pair<std::int32_t, std::uint32_t>, 4> scriptKeys;
		if (packet.GetPosition() < packet.GetSize()) {
			scriptTick = (std::int32_t)std::min(packet.ReadVariableUint32(), (std::uint32_t)INT32_MAX);
			std::size_t count = std::min((std::size_t)packet.ReadValue<std::uint8_t>(), ScriptInputsCount);
			for (std::size_t i = 0; i < count && packet.GetPosition() < packet.GetSize(); i++) {
				std::int64_t keysTick = (std::int64_t)scriptTick - packet.ReadVariableInt32();
				std::uint32_t pressedKeys = packet.ReadVariableUint32();
				scriptKeys.push_back({ (std::int32_t)std::clamp<std::int64_t>(keysTick, 0, INT32_MAX), pressedKeys });
			}
		}

		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || peerDesc->Player == nullptr || peerDesc->Player->_playerIndex != playerIndex) {
			return true;
		}

		if (TrackUpdateArrival(peerDesc->AntiCheat, serverNowMs)) {
			if (peerDesc->LastUpdated != UINT64_MAX && peerDesc->AntiCheat.Movement.HasLastPos()) {
				peerDesc->AntiCheat.GapStartPos = peerDesc->AntiCheat.Movement.GetLastPos();
			} else {
				peerDesc->AntiCheat.GapLengthMs = 0;
			}
		}

		// Drop stale/out-of-order updates (unreliable channel), and everything sent before a
		// server-initiated warp/respawn is acknowledged (LastUpdated is parked at UINT64_MAX until then,
		// so the client's pre-warp positions never reach the teleport check below)
		if DEATH_UNLIKELY(peerDesc->LastUpdated >= now || now > MaxClientTime) {
			return true;
		}

		auto* remotePlayerOnServer = runtime_cast<RemotePlayerOnServer>(peerDesc->Player);
		if DEATH_UNLIKELY(remotePlayerOnServer == nullptr) {
			return true;
		}

		FrameStatistics::ScopedTimer timer("Anti-cheat");

#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr && scriptTick >= 0) {
			// Also of a spectator, its script runs from the beginning
			std::int32_t firstTick = (scriptKeys.empty() ? scriptTick
				: std::clamp(scriptKeys[0].first, std::max<std::int32_t>(scriptTick - ScriptInputsTicks, 0), scriptTick));
			_scripts->SetSandboxStart(peerDesc->ClientID, firstTick, serverNowMs);
		}
#endif

		// Anti-cheat: both the client and the server simulate this player, and their views of it always deviate a
		// little (latency, jitter, a different frame rate), so nothing here is treated as cheating on its own -
		// a violation only adds to a suspicion score that decays over time, see ReportCheatViolation(). Only a clear
		// violation is also corrected, because a correction snaps the client back, and a bound below what the
		// physics really produces would rubber-band honest players.
		const float maxPlausibleSpeed = GetMaxPlausibleSpeed();
		auto& antiCheat = peerDesc->AntiCheat;

		peerDesc->LastUpdated = now;

		AntiCheatMode antiCheatMode = _networkManager->GetServerConfiguration().AntiCheat;
		bool isStrict = (antiCheatMode == AntiCheatMode::Strict);

		CheckClientClockDrift(peer, *peerDesc, now, serverNowMs);

		// A spectator's position is just its camera - it isn't simulated, isn't sent to anyone else and jumps across
		// the level every time they lock onto another player, so there is nothing to cheat and nothing to check.
		// A dead player isn't synced at all (see SyncWithServer()).
		bool isSpectating = ((peerDesc->IsSpectating & SpectateMode::Mask) != SpectateMode::None);
		bool checkMovement = (!isSpectating && remotePlayerOnServer->_health > 0);
		if (!isSpectating && serverNowMs < antiCheat.CameraPosUntilMs &&
			(flags & RemotePlayerOnServer::PlayerFlags::IsSpectating) == RemotePlayerOnServer::PlayerFlags::IsSpectating) {
			// The camera can be anywhere, it would look like an impossible move of the player who just started to play
			return true;
		}

		Vector2f reportedPos = Vector2f(posX, posY);
		Vector2f acceptedPos = reportedPos;
		float acceptedSpeedX = speedX, acceptedSpeedY = speedY;
		bool corrected = false;

		if (std::abs(acceptedSpeedX) > maxPlausibleSpeed || std::abs(acceptedSpeedY) > maxPlausibleSpeed) {
			// The speed only drives the server-side simulation of this player until the next update, so clamping it
			// is enough and the client isn't corrected. It's sent in every update, so it's counted once per second.
			// A script can set any speed, it's limited only when the player moves by it.
			if (checkMovement && serverNowMs - antiCheat.SpeedViolationMs >= 1000 && !GetMovementContext(peer, remotePlayerOnServer).HasScriptedSpeed) {
				antiCheat.SpeedViolationMs = serverNowMs;
				char details[64];
				std::size_t length = formatInto(details, "speed {:.1f}, {:.1f}", acceptedSpeedX, acceptedSpeedY);
				ReportCheatViolation(peer, *peerDesc, CheatViolation::ImplausibleSpeed, 0.5f, { details, length });
			}
			acceptedSpeedX = std::clamp(acceptedSpeedX, -maxPlausibleSpeed, maxPlausibleSpeed);
			acceptedSpeedY = std::clamp(acceptedSpeedY, -maxPlausibleSpeed, maxPlausibleSpeed);
		}

		if (!checkMovement) {
			antiCheat.Movement.Reset();
			antiCheat.GapLengthMs = 0;
			for (auto& move : antiCheat.UnexplainedMoves) {
				move.CanBeReturned = false;
			}
		} else if (ReviewUnexplainedMoves(peer, *peerDesc, serverNowMs, acceptedPos)) {
			corrected = true;
		} else {
			Vector2f serverPos = remotePlayerOnServer->_pos;
			if (!antiCheat.Movement.HasLastPos()) {
				// Just spawned, so it has to start where the server put it
				antiCheat.Movement.Reset(serverPos, serverNowMs);
				antiCheat.SpawnGraceUntilMs = serverNowMs + AntiCheatSpawnGraceMs;
				antiCheat.SpawnReturnUntilMs = antiCheat.SpawnGraceUntilMs;
				antiCheat.SpawnPos = serverPos;
			}
			if (antiCheat.SpawnGraceUntilMs != 0) {
				if (serverNowMs < antiCheat.SpawnGraceUntilMs &&
					(reportedPos - antiCheat.Movement.GetLastPos()).SqrLength() > AntiCheatSpawnDistance * AntiCheatSpawnDistance) {
					return true;
				}
				antiCheat.SpawnGraceUntilMs = 0;
			}

			// The server's own view of the player isn't an explanation of a move, because between the updates it's driven
			// by the speed the client reported
			Vector2f fromPos = antiCheat.Movement.GetLastPos();
			bool isMoveKnown = antiCheat.Movement.HasLastPos();
			const Scripting::PlayerMoves* scriptMoves = GetScriptPlayerMoves();
			Scripting::PlayerScriptSandbox* scriptSandbox = GetScriptSandbox(*peerDesc, remotePlayerOnServer);
			if (scriptMoves != nullptr) {
				TrackScriptCallbacks(antiCheat, fromPos, reportedPos, antiCheat.Movement.GetElapsedMs(serverNowMs), serverNowMs);
				if (remotePlayerOnServer->_carryingObject != nullptr) {
					antiCheat.CarriedMs = serverNowMs;
				}
			}
			MovementContext context = GetMovementContext(peer, remotePlayerOnServer);
			MovementVerdict verdict = antiCheat.Movement.Check(context, reportedPos, serverNowMs, now);

			if ((verdict.Violation != MovementViolation::None || verdict.MayBeWarp) && serverNowMs < antiCheat.SpawnReturnUntilMs &&
				(reportedPos - antiCheat.SpawnPos).SqrLength() <= AntiCheatSpawnReturnDistance * AntiCheatSpawnReturnDistance) {
				// The previous actor was near enough for its last updates to be accepted, only this one is from the spawned player
				antiCheat.Movement.Reset(reportedPos, serverNowMs);
				antiCheat.SpawnReturnUntilMs = 0;
				isMoveKnown = false;
				verdict = {};
			}

			if (verdict.IsRejected() || (!isStrict && verdict.MayBeWarp)) {
				// The client takes warps on its own, so it may take a fast warp a moment before the server does - the
				// server then performs the same warp instead, so a lap is counted and the other peers see a teleport.
				// The warp parks the updates of this player until the client acknowledges it.
				WarpFlags warpFlags;
				// It could run to the warp and also continue from its target since the last update. Both clocks have to agree on
				// the time, otherwise a pause would be enough to get to any warp.
				float distance = maxPlausibleSpeed * FrameTimer::FramesPerSecond * std::min(verdict.ElapsedMs, verdict.ElapsedClientMs) / 1000.0f;
				if (isStrict) {
					distance = std::min(distance, AntiCheatStrictWarpDistance);
				}
				if (verdict.Violation != MovementViolation::InsideWall && IsPlausibleClientWarp(fromPos, reportedPos, distance, warpFlags)) {
					LOGD("[MP] Player {} \"{}\" took a warp on the client first, warping on the server too", playerIndex, peerDesc->PlayerName);
					antiCheat.Movement.Reset(reportedPos, serverNowMs);
					remotePlayerOnServer->WarpToPosition(reportedPos, warpFlags | WarpFlags::Fast);
					return true;
				}
			}

			// Before the verdict is changed below
			bool isLongMove = (verdict.MayBeWarp || verdict.Violation == MovementViolation::TooFast || verdict.Violation == MovementViolation::Jump);
			DEATH_UNUSED bool isUnexplained = false;
			if (antiCheatMode == AntiCheatMode::Disabled) {
				if (verdict.IsRejected()) {
					antiCheat.Movement.Reset(reportedPos, serverNowMs);
					verdict.Violation = MovementViolation::None;
				}
			}
#if defined(WITH_ANGELSCRIPT)
			else if (scriptMoves != nullptr && (verdict.MayBeWarp || verdict.Violation == MovementViolation::TooFast ||
				verdict.Violation == MovementViolation::ThroughWall || verdict.Violation == MovementViolation::Jump ||
				(verdict.Violation == MovementViolation::InsideWall && scriptSandbox != nullptr))) {
				ScriptMoveMatch match = MatchScriptMove(antiCheat, fromPos, reportedPos, verdict.ElapsedMs, serverNowMs);
				bool isUndecided = (scriptSandbox != nullptr && verdict.Violation != MovementViolation::None && match != ScriptMoveMatch::Triggered);
				if (!isUndecided && match == ScriptMoveMatch::AnyPosition && isStrict && verdict.Violation == MovementViolation::TooFast) {
					// A script teleports players from time to time, but a sped up player is too fast again and again
					if (serverNowMs - antiCheat.ScriptJumpWindowMs > AntiCheatScriptJumpWindowMs) {
						antiCheat.ScriptJumpWindowMs = serverNowMs;
						antiCheat.ScriptJumpCount = 0;
					}
					antiCheat.ScriptJumpCount++;
				}
				if (!isUndecided && (match == ScriptMoveMatch::KnownPosition || match == ScriptMoveMatch::Triggered ||
					(match == ScriptMoveMatch::AnyPosition && verdict.Violation != MovementViolation::None &&
						(!isStrict || antiCheat.ScriptJumpCount < AntiCheatScriptJumpCount)))) {
					antiCheat.Movement.Reset(reportedPos, serverNowMs);
					verdict.Violation = MovementViolation::None;
				} else if (isUndecided || (match == ScriptMoveMatch::None && verdict.Violation != MovementViolation::None && scriptMoves->CanChangePosition())) {
					// The script isn't known to do it, but the client may be only ahead of the server, so it's accepted
					// for now and judged a moment later
					if (isUndecided && !verdict.MayBeWarp && verdict.Violation == MovementViolation::TooFast && !antiCheat.UnexplainedMoves.empty() &&
						antiCheat.UnexplainedMoves.back().Verdict.Violation == MovementViolation::TooFast &&
						serverNowMs - antiCheat.UnexplainedMoves.back().TimeMs < AntiCheatMoveViolationIntervalMs) {
						// All of it has to be explained by the script, a player that is still too fast would make too many of them
						antiCheat.UnexplainedMoves.back().Verdict.Amount += verdict.Amount;
					} else if (antiCheat.UnexplainedMoves.size() < AntiCheatMaxUnexplainedMoves) {
						bool isWall = (verdict.Violation == MovementViolation::ThroughWall || verdict.Violation == MovementViolation::InsideWall);
						bool isPossible = (match != ScriptMoveMatch::None || (isWall &&
							(scriptMoves->AllFlags & Scripting::PlayerMoveFlags::Walls) == Scripting::PlayerMoveFlags::Walls));
						antiCheat.UnexplainedMoves.push_back({ verdict, fromPos, reportedPos, serverNowMs, true, isPossible });
						isUnexplained = isLongMove;
					}
					antiCheat.Movement.ContinueAfterReject(reportedPos, verdict.Violation == MovementViolation::TooFast && !verdict.MayBeWarp);
					verdict.Violation = MovementViolation::None;
				}
			}
#endif
			if (verdict.IsRejected()) {
				acceptedPos = antiCheat.Movement.GetSafePos();
				corrected = true;
			}
#if defined(WITH_ANGELSCRIPT)
			if (scriptSandbox != nullptr) {
				for (const auto& [tick, pressedKeys] : scriptKeys) {
					scriptSandbox->AddKeys(tick, pressedKeys);
				}
				scriptSandbox->AddMove(isMoveKnown ? fromPos : reportedPos, reportedPos, now, scriptTick, isLongMove, isUnexplained, serverNowMs);
			}
#endif

			if (verdict.Violation == MovementViolation::MovedFrozen) {
				// The key that thaws the player sooner may have been lost, so it's counted only once for every time it's frozen
				if (antiCheat.FrozenReported) {
					verdict.Violation = MovementViolation::None;
				}
				antiCheat.FrozenReported = true;
			}

			if (isStrict) {
				CheckConnectionGaps(peer, *peerDesc, reportedPos, serverNowMs);
			}

			if (antiCheat.Movement.GetKeylessRunMs() >= AntiCheatKeylessRunMs && serverNowMs - antiCheat.KeylessRunLoggedMs >= AntiCheatNotifyIntervalMs) {
				// Too weak to be counted, keys can get lost on the way and analog sticks don't have to use them at all
				antiCheat.KeylessRunLoggedMs = serverNowMs;
				LOGW("[AC] Player {} \"{}\" [{}] runs without holding any key for {} ms (not counted)", playerIndex, peerDesc->PlayerName,
					peer, antiCheat.Movement.GetKeylessRunMs());
			}

			// Every rejected move is returned, but they aren't counted one by one - a single cause can make several of them
			if (verdict.Violation != MovementViolation::None && serverNowMs - antiCheat.MoveViolationMs >= AntiCheatMoveViolationIntervalMs) {
				ReportMoveViolation(peer, *peerDesc, verdict, fromPos, reportedPos, serverNowMs);
			}
		}

		if (corrected) {
			// Snap the client back to its last accepted position. Its updates that are already in flight still carry the
			// rejected position, so they're dropped until it acknowledges the correction (the same grace as for
			// a warp) - otherwise each of them would count as another violation.
			SuspendPlayerUpdates(*peerDesc, acceptedPos, true);
			SendPlayerMoveInstantly(peer, remotePlayerOnServer, acceptedPos, Vector2f(acceptedSpeedX, acceptedSpeedY));
		}

		constexpr RemotePlayerOnServer::PlayerFlags IdleFlags = RemotePlayerOnServer::PlayerFlags::InMenu | RemotePlayerOnServer::PlayerFlags::InConsole;
		bool wasIdle = (remotePlayerOnServer->Flags & IdleFlags) != RemotePlayerOnServer::PlayerFlags::None;
		bool isIdle = (flags & IdleFlags) != RemotePlayerOnServer::PlayerFlags::None;

		remotePlayerOnServer->SyncWithServer(acceptedPos, Vector2f(acceptedSpeedX, acceptedSpeedY), flags,
			now <= std::uint64_t(INT64_MAX / 1000) ? std::int64_t(now) * 1000 : -1);

		if (wasIdle != isIdle) {
			// Broadcast idle state to all other players
			MemoryStream packet2(6);
			packet2.WriteVariableUint32(playerIndex);
			packet2.WriteValue<std::uint8_t>(isIdle ? 0x01 : 0x00);
			packet2.WriteVariableUint32(0);

			_networkManager->SendTo([this, self = peer](const Peer& peer) {
				if (peer == self) {
					return false;
				}
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::MarkRemoteActorAsPlayer, packet2);
		}
		return true;
	}

	bool MpLevelHandler::HandleClientPacketPlayerKeyPress(const Peer& peer, std::uint8_t channelId, ArrayView<const std::uint8_t> data, std::uint64_t serverNowMs)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		std::uint64_t pressedKeys = packet.ReadVariableUint64();

		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || peerDesc->Player == nullptr || peerDesc->Player->_playerIndex != playerIndex) {
			return true;
		}

		if (auto* remotePlayerOnServer = runtime_cast<RemotePlayerOnServer>(peerDesc->Player)) {
			if (channelId != (std::uint8_t)NetworkChannel::UnreliableUpdates) {
				// A press released in the same frame is still seen in it, see OnEndFrame()
				remotePlayerOnServer->PressedKeys = pressedKeys | (remotePlayerOnServer->PressedKeys & ~remotePlayerOnServer->PressedKeysLast);
				// A key released and pressed again in it is a new press
				remotePlayerOnServer->PressedKeysLast &= remotePlayerOnServer->PressedKeys;
				remotePlayerOnServer->ReceivedKeys = pressedKeys;
#if defined(WITH_WEBSOCKET)
				// Everything comes on a single channel and in order there, so any of the keys prove it too
				if (!peer.IsWebSocket()) {
					return true;
				}
#else
				return true;
#endif
			}

			// The copy is only a proof that the connection delivers what is sent as the updates
			auto& antiCheat = peerDesc->AntiCheat;
			if (antiCheat.UpdateArrivedMs != 0 && antiCheat.KeysInGapMs == 0 && serverNowMs >= antiCheat.UpdateArrivedMs + AntiCheatKeysInGapMs) {
				antiCheat.KeysInGapMs = serverNowMs;
			}
		}

		//LOGD("Player {} pressed 0x{:.8x}, last state was 0x{:.8x}", playerIndex, it->second.PressedKeys & 0xffffffffu, prevState);
		return true;
	}

	bool MpLevelHandler::HandleClientPacketPlayerChangeWeaponRequest(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		std::uint8_t weaponType = packet.ReadValue<std::uint8_t>();

		LOGD("[MP] ClientPacketType::PlayerChangeWeaponRequest [{}] - playerIndex: {}, weaponType: {}", peer, playerIndex, weaponType);

		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || peerDesc->Player == nullptr || peerDesc->Player->_playerIndex != playerIndex) {
			LOGD("[MP] ClientPacketType::PlayerChangeWeaponRequest [{}] - Invalid playerIndex ({})", peer, playerIndex);
			return true;
		}

		const auto& playerAmmo = peerDesc->Player->GetWeaponAmmo();
		if (weaponType >= playerAmmo.size() || playerAmmo[weaponType] == 0) {
			LOGD("[MP] ClientPacketType::PlayerChangeWeaponRequest [{}] - playerIndex: {} - No ammo in selected weapon", peer, playerIndex);

			// Request is denied, send the current weapon back to the client
			HandlePlayerWeaponChanged(peerDesc->Player, Actors::Player::SetCurrentWeaponReason::Rollback);
			return true;
		}

		peerDesc->Player->SetCurrentWeapon((WeaponType)weaponType, Actors::Player::SetCurrentWeaponReason::User);
		return true;
	}

	bool MpLevelHandler::HandleClientPacketPlayerSpectateRequest(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		std::uint8_t enable = packet.ReadValue<std::uint8_t>();

		LOGD("[MP] ClientPacketType::PlayerSpectateRequest [{}] - playerIndex: {}, enable: {}", peer, playerIndex, enable);

		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || peerDesc->Player == nullptr || peerDesc->Player->_playerIndex != playerIndex) {
			LOGD("[MP] ClientPacketType::PlayerSpectateRequest [{}] - Invalid playerIndex ({})", peer, playerIndex);
			return true;
		}

		auto& serverConfig = _networkManager->GetServerConfiguration();
		if (!serverConfig.EnableSpectate) {
			// Spectate mode is disabled, deny the request
			return true;
		}
		bool isSpectating = ((peerDesc->IsSpectating & SpectateMode::Mask) != SpectateMode::None);
		if ((enable != 0) == isSpectating) {
			// Nothing to change - and asking to spectate again would turn a forced spectate mode into one the
			// player can leave, while leaving it without spectating would respawn the player at a spawn point
			return true;
		}
		if (enable == 0 && !CanLeaveSpectateMode(peer, *peerDesc)) {
			return true;
		}

		// An explicit request is activity, otherwise a player rejoining after an idle spectate would be moved back at once
		peerDesc->IdleElapsedFrames = 0.0f;

		if (enable != 0 && peerDesc->Player->_health <= 0 && IsCompetitiveRoundRunning()) {
			// The death has to be finished first, otherwise it would never count
			return true;
		}

		LOGI("Player {} \"{}\" [{}] {} spectating", playerIndex, peerDesc->PlayerName, peer, enable ? "started"_s : "stopped"_s);
		SetPlayerSpectateMode(peerDesc->Player, enable ? SpectateMode::Requested : SpectateMode::None);
		if (enable == 0) {
			StartRespawnCooldown(*peerDesc);
		}

		if (enable) {
			// A player entering spectate reduces the active count and can satisfy a win condition (e.g. elimination)
			CheckGameEnds();
		}
		return true;
	}

	bool MpLevelHandler::HandleClientPacketPlayerChangeCharacter(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		PlayerType playerType = (PlayerType)packet.ReadValue<std::uint8_t>();

		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || peerDesc->Player == nullptr || peerDesc->Player->_playerIndex != playerIndex) {
			LOGD("[MP] ClientPacketType::PlayerChangeCharacter [{}] - Invalid playerIndex ({})", peer, playerIndex);
			return true;
		}

		if DEATH_UNLIKELY(playerType != PlayerType::Jazz && playerType != PlayerType::Spaz && playerType != PlayerType::Lori) {
			LOGW("[MP] ClientPacketType::PlayerChangeCharacter [{}] - Invalid player type", peer);
			return true;
		}

		auto& serverConfig = _networkManager->GetServerConfiguration();
		if DEATH_UNLIKELY(!CanLeaveSpectateMode(peer, *peerDesc)) {
			// Forced spectators (e.g., a racer who already finished) can't rejoin by changing character
			LOGD("[MP] ClientPacketType::PlayerChangeCharacter [{}] - Forced to spectate", peer);
			return true;
		}

		std::uint8_t typeBit = (std::uint8_t)(1 << ((std::int32_t)playerType - (std::int32_t)PlayerType::Jazz));
		if DEATH_UNLIKELY((serverConfig.AllowedPlayerTypes & typeBit) == 0) {
			LOGW("[MP] ClientPacketType::PlayerChangeCharacter [{}] - Player type {} not allowed", peer, playerType);
			return true;
		}

		if (peerDesc->IsSpectating == SpectateMode::None && peerDesc->Player->_health <= 0) {
			// The respawn that follows would be skipped, and with it everything that depends on the death
			SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::CannotJoinNow));
			return true;
		}

		LOGI("Player {} \"{}\" [{}] changing character to {}", playerIndex, peerDesc->PlayerName, peer, playerType);

		// Respawn the player with the chosen character (also leaves spectate mode if currently spectating)
		peerDesc->PreferredPlayerType = playerType;
		peerDesc->IdleElapsedFrames = 0.0f;
		SetPlayerSpectateMode(peerDesc->Player, SpectateMode::None);
		StartRespawnCooldown(*peerDesc);
		return true;
	}

	bool MpLevelHandler::HandleClientPacketPlayerChangeTeamRequest(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint8_t requestedTeam = packet.ReadValue<std::uint8_t>();

		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || peerDesc->Player == nullptr) {
			LOGD("[MP] ClientPacketType::PlayerChangeTeamRequest [{}] - No player", peer);
			return true;
		}

		LOGI("Player {} \"{}\" [{}] requesting team change to {}", peerDesc->Player->_playerIndex, peerDesc->PlayerName, peer, requestedTeam);

		if (ChangePlayerTeam(peerDesc->Player, requestedTeam, false)) {
			SendMessage(peer, UI::MessageLevel::Info, ServerMessage(ServerMessageType::TeamJoined, ServerMessageTeam{peerDesc->Team}));
		} else {
			SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::CannotChangeTeam));
		}
		return true;
	}

	bool MpLevelHandler::HandleClientPacketPlayerAckWarped(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		std::uint64_t seqNum = packet.ReadVariableUint64();
		float posX = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
		float posY = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
		float speedX = packet.ReadValueAsLE<std::int16_t>() / 512.0f;
		float speedY = packet.ReadValueAsLE<std::int16_t>() / 512.0f;

		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || peerDesc->Player == nullptr || peerDesc->Player->_playerIndex != playerIndex) {
			LOGD("[MP] ClientPacketType::PlayerAckWarped [{}] - Invalid playerIndex ({})", peer, playerIndex);
			return true;
		}

		auto* mpPlayer = runtime_cast<RemotePlayerOnServer>(peerDesc->Player);
		if DEATH_UNLIKELY(mpPlayer == nullptr) {
			return true;
		}

		// Only honor an acknowledgement when the server actually initiated a warp/respawn for this
		// player - every such path parks LastUpdated at UINT64_MAX until the ack arrives. Otherwise a
		// client could send this at will to force an arbitrary resync (teleport past the anti-cheat).
		if (peerDesc->LastUpdated != UINT64_MAX || seqNum > MaxClientTime) {
			LOGD("[MP] ClientPacketType::PlayerAckWarped [{}] - No warp pending, ignoring", peer);
			return true;
		}

		// The client should acknowledge at (approximately) the position the server warped/respawned it to, or at the
		// shadow's current authoritative position. The shadow is still simulated in the meantime (it may be falling), so
		// the tolerance grows with the round-trip time, but a client that hanged for a moment is late by more than that.
		std::uint32_t rttMs = _networkManager->GetRoundTripTimeMs(peer);
		float maxAckDeviation = std::min(200.0f + GetMaxPlausibleSpeed() * FrameTimer::FramesPerSecond * (rttMs / 1000.0f), 800.0f);
		Vector2f ackPos(posX, posY);
		float ackDeviation = std::min((ackPos - mpPlayer->_pos).Length(), (ackPos - peerDesc->AntiCheat.SuspendedPos).Length());
		if (ackDeviation > maxAckDeviation && mpPlayer->_health <= 0) {
			// A dead player is not synced from the client at all and its respawn is acknowledged separately, so just
			// keep the server position
			ackPos = mpPlayer->_pos;
		} else if (ackDeviation > maxAckDeviation) {
			// Keep the warp pending and move the client to the authoritative position once more, it acknowledges
			// that one again - the client value is never trusted
			char details[64];
			std::size_t length = formatInto(details, "acknowledged {} px away", (std::int32_t)ackDeviation);
			if (_networkManager->GetServerConfiguration().AntiCheat == AntiCheatMode::Strict &&
				MatchScriptMove(peerDesc->AntiCheat, peerDesc->AntiCheat.SuspendedPos, ackPos, 0, GetAntiCheatTimeMs()) == ScriptMoveMatch::None) {
				// A client that hanged for a moment can be late with it, and its script can move it again
				ReportCheatViolation(peer, *peerDesc, CheatViolation::WarpMismatch, 1.0f, { details, length });
			}

			SuspendPlayerUpdates(*peerDesc, mpPlayer->_pos, true);
			SendPlayerMoveInstantly(peer, mpPlayer, mpPlayer->_pos, mpPlayer->_speed);
			return true;
		}

		LOGD("[MP] ClientPacketType::PlayerAckWarped [{}] - playerIndex: {}, seqNum: {}, x: {}, y: {}",
			peer, playerIndex, seqNum, ackPos.X, ackPos.Y);

		peerDesc->LastUpdated = seqNum;
		// The movement check continues from the acknowledged position, with a full budget if the server moved the player
		auto& movement = peerDesc->AntiCheat.Movement;
		if (movement.IsRejected() && (ackPos - movement.GetLastPos()).Length() <= maxAckDeviation) {
			movement.ResumeAfterReject(ackPos);
		} else {
			movement.Reset(ackPos, GetAntiCheatTimeMs());
		}
		mpPlayer->ForceResyncWithServer(ackPos, Vector2f(speedX, speedY));
		mpPlayer->_canTakeDamage = true;
		mpPlayer->_justWarped = true;
		// The client respawns with its own full health
		if (mpPlayer->_health > 0) {
			HandlePlayerSetHealth(mpPlayer, mpPlayer->_health);
		}
		return true;
	}

	bool MpLevelHandler::HandleServerPacketRpc(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		// The actor RPC handler can mutate arbitrary game state, so run it on the main thread rather than the
		// network thread. The packet buffer is freed as soon as this returns,
		// so copy it into an owned buffer.
		Array<std::uint8_t> buffer{NoInit, data.size()};
		if (data.size() > 0) {
			std::memcpy(buffer.data(), data.data(), data.size());
		}

		InvokeAsync([this, buffer = Death::move(buffer)]() {
			MemoryStream packet(buffer);
			std::uint32_t actorId = packet.ReadVariableUint32();

			std::shared_ptr<Actors::ActorBase> actor;
			{
				std::unique_lock lock(_lock);
				auto it = _remoteActors.find(actorId);
				if (it != _remoteActors.end()) {
					actor = it->second;
				}
			}
			if DEATH_LIKELY(actor != nullptr) {
				LOGD("[MP] ServerPacketType::Rpc - id: {}, {} bytes", actorId, buffer.size() - packet.GetPosition());
				actor->OnPacketReceived(packet);
			} else {
				LOGW("[MP] ServerPacketType::Rpc - id: {}, {} bytes - Actor not found", actorId, buffer.size() - packet.GetPosition());
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPeerSetProperty(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		PeerPropertyType type = (PeerPropertyType)packet.ReadValue<std::uint8_t>();
		DEATH_UNUSED std::uint64_t peerId = packet.ReadVariableUint64();

		switch (type) {
			case PeerPropertyType::Connected:
			case PeerPropertyType::Disconnected: {
				std::uint8_t playerNameLength = packet.ReadValue<std::uint8_t>();
				String playerName = ReadString(packet, playerNameLength);

				LOGD("[MP] ServerPacketType::PeerSetProperty - type: {}, peer: 0x{:.8x}, name: \"{}\"",
					type, peerId, playerName);

				InvokeAsync([this, type, playerName = Death::move(playerName)]() mutable {
					if (type == PeerPropertyType::Connected) {
						// TRANSLATORS: Message in the console in multiplayer, {} is player name, keep \f[...] formatting as it is
						_console->WriteLine(UI::MessageLevel::Info, _f("\f[c:#d0705d]{}\f[/c] connected", playerName));
					} else {
						// TRANSLATORS: Message in the console in multiplayer, {} is player name, keep \f[...] formatting as it is
						_console->WriteLine(UI::MessageLevel::Info, _f("\f[c:#d0705d]{}\f[/c] disconnected", playerName));
					}
				});
				break;
			}
			case PeerPropertyType::Roasted: {
				std::uint8_t victimNameLength = packet.ReadValue<std::uint8_t>();
				String victimName = ReadString(packet, victimNameLength);

				std::uint64_t attackerPeerId = packet.ReadVariableUint64();

				std::uint8_t attackerNameLength = packet.ReadValue<std::uint8_t>();
				String attackerName = ReadString(packet, attackerNameLength);

				LOGD("[MP] ServerPacketType::PeerSetProperty - type: {}, victim: 0x{:.8x}, victim-name: \"{}\", attacker: 0x{:.8x}, attacker-name: \"{}\"",
					type, peerId, victimName, attackerPeerId, attackerName);

				InvokeAsync([this, peerId, attackerPeerId, victimName = Death::move(victimName), attackerName = Death::move(attackerName)]() mutable {
#if defined(WITH_ANGELSCRIPT)
					if (_scripts != nullptr) {
						auto findPlayer = [this](std::uint64_t clientID) -> std::int32_t {
							if (clientID == _localClientID) {
								return (!_players.empty() ? _scripts->GetScriptPlayerID(_players[0]) : -1);
							}
							for (const auto& [actorId, info] : _playerNames) {
								if (info.ClientID == clientID) {
									return std::int32_t(actorId);
								}
							}
							return -1;
						};
						std::int32_t victimID = findPlayer(peerId);
						if (victimID >= 0) {
							_scripts->OnRoast(victimID, !attackerName.empty() ? findPlayer(attackerPeerId) : -1);
						}
					}
#endif
					if (!attackerName.empty()) {
						// TRANSLATORS: Message in the console in multiplayer when a player is killed by another player, first {} is victim name, second {} is attacker name, keep \f[...] formatting as it is
						_console->WriteLine(UI::MessageLevel::Info, _f("\f[c:#d0705d]{}\f[/c] was roasted by \f[c:#d0705d]{}\f[/c]",
							victimName, attackerName));
					} else {
						// TRANSLATORS: Message in the console in multiplayer when a player is killed by an enemy or a hazard (not by another player), {} is player name, keep \f[...] formatting as it is
						_console->WriteLine(UI::MessageLevel::Info, _f("\f[c:#d0705d]{}\f[/c] was roasted by environment",
							victimName));
					}
				});
				break;
			}
			case PeerPropertyType::ClientID: {
				std::uint32_t clientID = packet.ReadVariableUint32();
				LOGD("[MP] ServerPacketType::PeerSetProperty - type: {}, clientID: {}", type, clientID);
				InvokeAsync([this, clientID]() {
					_localClientID = clientID;
				});
				break;
			}
		}
		return false;
	}

	bool MpLevelHandler::HandleServerPacketLoadLevel(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		// Start to ignore all incoming packets, because they no longer belong to this handler
		*_ignorePackets = true;

		LOGD("[MP] ServerPacketType::LoadLevel");
		return false;
	}

	bool MpLevelHandler::HandleServerPacketLevelSetProperty(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		LevelPropertyType propertyType = (LevelPropertyType)packet.ReadValue<std::uint8_t>();
		switch (propertyType) {
			case LevelPropertyType::State: {
				LevelState state = (LevelState)packet.ReadValue<std::uint8_t>();
				std::int32_t gameTimeLeft = packet.ReadVariableInt32();
				float elapsedFrames = packet.ReadValueAsLE<float>();

				LOGD("[MP] ServerPacketType::LevelSetProperty::State - state: {}, timeLeft: {:.1f}", state, (float)gameTimeLeft * 0.01f);

				InvokeAsync([this, state, gameTimeLeft, elapsedFrames]() {
					if (!_checkpointCreated && isFinite(elapsedFrames)) {
						// What moves by the time of the level (platforms) is created next, UpdateAllActors keeps it in sync then
						_elapsedFrames = std::clamp(elapsedFrames, 0.0f, float(MaxElapsedFrames));
					}
					bool wasRunning = (_levelState == LevelState::Running);
					_levelState = state;
					_gameTimeLeft = (float)gameTimeLeft * 0.01f;

					if (_levelState != LevelState::Ending) {
						// The standings and the overtime of the previous round must not carry over into this one
						_roundResults.clear();
						_overtimeStarted = false;
						_overtimeTimeLeft = 0.0f;
					}

					switch (_levelState) {
						case LevelState::WaitingForMinPlayers: {
							// gameTimeLeft is reused for waitingForPlayerCount in this state
							_waitingForPlayerCount = gameTimeLeft;
							break;
						}
						case LevelState::Countdown3: {
							static_cast<UI::Multiplayer::MpHUD*>(_hud.get())->ShowCountdown(3);
							_modeOvertime = false;
							_overtimeScoreCap = 0;
							LOGI("Starting round...");
							break;
						}
						case LevelState::Countdown2: {
							static_cast<UI::Multiplayer::MpHUD*>(_hud.get())->ShowCountdown(2);
							break;
						}
						case LevelState::Countdown1: {
							static_cast<UI::Multiplayer::MpHUD*>(_hud.get())->ShowCountdown(1);
							break;
						}
						case LevelState::Running: {
							const auto& serverConfig = _networkManager->GetServerConfiguration();
							if (serverConfig.GameMode != MpGameMode::Cooperation && !wasRunning) {
								static_cast<UI::Multiplayer::MpHUD*>(_hud.get())->ShowCountdown(0);
							}
							break;
						}
					}
				});
				break;
			}
			case LevelPropertyType::GameMode: {
				std::uint8_t flags = packet.ReadValue<std::uint8_t>();
				MpGameMode gameMode = (MpGameMode)packet.ReadValue<std::uint8_t>();
				std::uint8_t teamCount = packet.ReadValue<std::uint8_t>();
				std::uint8_t teamId = packet.ReadValue<std::uint8_t>();
				std::uint8_t allowedPlayerTypes = packet.ReadValue<std::uint8_t>();
				std::int32_t initialPlayerHealth = packet.ReadVariableInt32();
				std::uint32_t maxGameTimeSecs = packet.ReadVariableUint32();
				std::uint32_t totalKills = packet.ReadVariableUint32();
				std::uint32_t totalLaps = packet.ReadVariableUint32();
				std::uint32_t totalTreasureCollected = packet.ReadVariableUint32();
				bool colorizePlayersByTeam = (packet.ReadValue<std::uint8_t>() != 0);
				// Not sent by older servers, where it reads as zero
				std::uint8_t flags2 = packet.ReadValue<std::uint8_t>();

				LOGD("[MP] ServerPacketType::LevelSetProperty::GameMode - mode: {}", gameMode);

				auto& serverConfig = _networkManager->GetServerConfiguration();
				// Already resolved by the server; the view eases to the new size, see OnEndFrame()
				serverConfig.AllowExtendedView = (flags2 & 0x01) != 0;
				serverConfig.AllowExtendedViewSet = true;
				serverConfig.GameMode = gameMode;
				serverConfig.ColorizePlayersByTeam = colorizePlayersByTeam;
				serverConfig.ReforgedGameplay = (flags & 0x01) != 0;
				serverConfig.AllowLedgeClimb = (flags & 0x02) != 0;
				serverConfig.Elimination = (flags & 0x04) != 0;
				serverConfig.EnableSpectate = (flags & 0x08) != 0;
				// Already resolved by the server, so it counts as explicit here and the game mode is not re-applied
				serverConfig.PlayerStacking = (flags & 0x10) != 0;
				serverConfig.PlayerStackingSet = true;
				serverConfig.AllowTeamSelection = (flags & 0x20) != 0;
				serverConfig.FriendlyFire = (flags & 0x40) != 0;
				serverConfig.AutoBalanceTeams = (flags & 0x80) != 0;
				serverConfig.TeamCount = teamCount;
				serverConfig.AllowedPlayerTypes = allowedPlayerTypes;
				serverConfig.InitialPlayerHealth = initialPlayerHealth;
				serverConfig.MaxGameTimeSecs = maxGameTimeSecs;
				serverConfig.TotalKills = totalKills;
				serverConfig.TotalLaps = totalLaps;
				serverConfig.TotalTreasureCollected = totalTreasureCollected;

				_isReforged = serverConfig.ReforgedGameplay;

				if (auto peerDesc = _networkManager->GetPeerDescriptor(LocalPeer)) {
					peerDesc->Team = teamId;
				}

				// Re-apply team colors to all visible players now that the mode / team-coloring flag is
				// (re)synced (touches the renderer, so defer to the main thread; a no-op when disabled).
				// _playerNames is the set of remote players (the local players live in _players).
				InvokeAsync([this, gameMode]() {
					// Build the game-mode rules object so this client can draw the mode-specific HUD; the
					// game-mode logic itself stays server-authoritative.
					_gameMode = CreateGameMode(gameMode);
					ActivateDifficultyEvents(gameMode);

					for (auto* player : _players) {
						player->RefreshColorPalette();
					}
					for (auto& [actorId, playerName] : _playerNames) {
						RecolorRemoteActor(actorId, playerName.FurColor, playerName.Team, playerName.ModeFlags);
					}
				});
				break;
			}
			case LevelPropertyType::Music: {
				std::uint8_t flags = packet.ReadValue<std::uint8_t>();
				std::uint32_t pathLength = packet.ReadVariableUint32();
				if DEATH_UNLIKELY(pathLength > 512) {
					// Refuse an implausibly long (attacker-controlled) length before allocating a buffer for it
					LOGW("[MP] ServerPacketType::LevelSetProperty::Music - Malformed packet");
					return true;
				}
				String path = ReadString(packet, pathLength);
				if DEATH_UNLIKELY(!path.empty() && !Formats::LevelFile::IsSafeTileSetPath(path)) {
					LOGW("[MP] ServerPacketType::LevelSetProperty::Music - Malformed packet");
					return true;
				}

				LOGD("[MP] ServerPacketType::LevelSetProperty::Music - path: \"{}\", flags: {}", path, flags);

				InvokeAsync([this, flags, path = Death::move(path)]() {
					bool setDefault = (flags & 0x01) != 0;
					bool forceReload = (flags & 0x02) != 0;
					BeginPlayMusic(path, setDefault, forceReload);
				});
				break;
			}
			case LevelPropertyType::LevelText: {
				std::uint32_t textId = packet.ReadVariableUint32();
				std::uint32_t textLength = packet.ReadVariableUint32();
				if DEATH_UNLIKELY(textId >= Formats::LevelTextsChunk::MaxTexts || textLength > 8192) {
					// Refuse an implausibly long (attacker-controlled) length before allocating a buffer for it
					LOGW("[MP] ServerPacketType::LevelSetProperty::LevelText - Malformed packet");
					return true;
				}
				String text = ReadString(packet, textLength);

				LOGD("[MP] ServerPacketType::LevelSetProperty::LevelText - textId: {}, length: {}", textId, textLength);

				// Call the base directly - the override only rebroadcasts on a server, but this is the receiving end
				InvokeAsync([this, textId, text = Death::move(text)]() {
					LevelHandler::OverrideLevelText(textId, text);
				});
				break;
			}
			case LevelPropertyType::Weather: {
				WeatherType weatherType = (WeatherType)packet.ReadValue<std::uint8_t>();
				std::uint8_t weatherIntensity = packet.ReadValue<std::uint8_t>();

				LOGD("[MP] ServerPacketType::LevelSetProperty::Weather - type: {}, intensity: {}", (std::uint32_t)weatherType, weatherIntensity);

				// Call the base directly, so the client doesn't try to rebroadcast what it just received
				InvokeAsync([this, weatherType, weatherIntensity]() {
					LevelHandler::SetWeather(weatherType, weatherIntensity);
				});
				break;
			}
			case LevelPropertyType::BossHealth: {
				std::int32_t health = packet.ReadVariableInt32();
				std::int32_t maxHealth = packet.ReadVariableInt32();

				LOGD("[MP] ServerPacketType::LevelSetProperty::BossHealth - health: {}, maxHealth: {}", health, maxHealth);

				// Read by the HUD on the main thread through GetActiveBossHealth()
				InvokeAsync([this, health, maxHealth]() {
					_activeBossHealth = health;
					_activeBossMaxHealth = maxHealth;
				});
				break;
			}
			case LevelPropertyType::Overtime: {
				std::int32_t timeLeft = packet.ReadVariableInt32();
				// The overtime of a custom mode also sends whether it's one and its score cap
				bool modeOvertime = false;
				std::uint32_t scoreCap = 0;
				if (packet.GetPosition() < packet.GetSize()) {
					modeOvertime = (packet.ReadValue<std::uint8_t>() != 0);
					scoreCap = packet.ReadVariableUint32();
				}

				LOGD("[MP] ServerPacketType::LevelSetProperty::Overtime - timeLeft: {:.1f}", (float)timeLeft * 0.01f);

				// The countdown itself runs locally from here (the HUD reads it on the main thread)
				InvokeAsync([this, timeLeft, modeOvertime, scoreCap]() {
					_overtimeTimeLeft = (float)timeLeft * 0.01f;
					_overtimeStarted = (_overtimeTimeLeft > 0.0f);
					_modeOvertime = modeOvertime;
					_overtimeScoreCap = scoreCap;
				});
				break;
			}
			case LevelPropertyType::Countdown: {
				std::int32_t secsLeft = packet.ReadVariableInt32();
				InvokeAsync([this, secsLeft]() {
					static_cast<UI::Multiplayer::MpHUD*>(_hud.get())->ShowCountdown(secsLeft);
				});
				break;
			}
			case LevelPropertyType::WaterLevel: {
				float waterLevel = packet.ReadValueAsLE<float>();
				float waterLevelTarget = packet.ReadValueAsLE<float>();

				LOGD("[MP] ServerPacketType::LevelSetProperty::WaterLevel - level: {}, target: {}", waterLevel, waterLevelTarget);
				if DEATH_UNLIKELY(!isFinite(waterLevel) || !isFinite(waterLevelTarget)) {
					break;
				}

				InvokeAsync([this, waterLevel, waterLevelTarget]() {
					_waterLevel = waterLevel;
					_waterLevelTarget = waterLevelTarget;
				});
				break;
			}
			case LevelPropertyType::SpectateFocus: {
				std::uint32_t value = packet.ReadVariableUint32();
				std::uint32_t actorId = (value == 0 ? SpectateFreeCamera : value - 1);

				LOGD("[MP] ServerPacketType::LevelSetProperty::SpectateFocus - actorId: {}", (std::int32_t)actorId);

				InvokeAsync([this, actorId]() {
					_spectateFocusActorId = actorId;
				});
				break;
			}
			default: {
				LOGD("[MP] ServerPacketType::LevelSetProperty - Received unknown property {}", (std::uint32_t)propertyType);
				break;
			}
		}
		return true;
	}

	bool MpLevelHandler::HandleServerPacketShowInGameLobby(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint8_t flags = packet.ReadValue<std::uint8_t>();
		std::uint8_t allowedPlayerTypes = packet.ReadValue<std::uint8_t>();

		bool hasWelcomeMessage = (flags & 0x04) != 0;
		String welcomeMessage;
		if (hasWelcomeMessage) {
			std::uint32_t welcomeMessageLength = packet.ReadVariableUint32();
			if DEATH_UNLIKELY(welcomeMessageLength > MaxWelcomeMessageLength) {
				// Refuse an implausibly long (attacker-controlled) length before allocating a buffer for it
				LOGW("[MP] ServerPacketType::ShowInGameLobby - Malformed packet");
				return true;
			}
			welcomeMessage = ReadString(packet, welcomeMessageLength);
		}
		if (flags & 0x08) {
			// TODO: Welcome server logo
			std::uint32_t serverLogoLength = packet.ReadVariableUint32();
			if DEATH_UNLIKELY(serverLogoLength > 262144) {
				LOGW("[MP] ServerPacketType::ShowInGameLobby - Malformed packet");
				return true;
			}
			Array<std::uint8_t> serverLogo{NoInit, serverLogoLength};
			packet.Read(serverLogo.data(), serverLogoLength);
		}

		LOGD("[MP] ServerPacketType::ShowInGameLobby - flags: 0x{:.2x}, allowedPlayerTypes: 0x{:.2x}, message: \"{}\"",
			flags, allowedPlayerTypes, welcomeMessage);

		// The welcome message is applied on the main thread too, because the lobby UI reads it there
		InvokeAsync([this, flags, allowedPlayerTypes, hasWelcomeMessage, welcomeMessage = Death::move(welcomeMessage)]() mutable {
			if (hasWelcomeMessage) {
				auto& serverConfig = _networkManager->GetServerConfiguration();
				serverConfig.WelcomeMessage = Death::move(welcomeMessage);
			}
			if ((flags & 0x01) != 0 && _inGameLobby != nullptr) {
				_changingCharacterInLobby = false; // Server-driven lobby is the initial join, not a player-initiated change
				_inGameLobby->SetAllowedPlayerTypes(allowedPlayerTypes);
				// The player has no team yet
				_inGameLobby->SetTeamInfo(NoPreferredTeam);
				if (flags & 0x02) {
					_inGameLobby->Show();
				} else {
					_inGameLobby->Hide();
				}
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketFadeOut(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::int32_t fadeOutDelay = packet.ReadVariableInt32();

		LOGD("[MP] ServerPacketType::FadeOut - delay: {}", fadeOutDelay);

		InvokeAsync([this, fadeOutDelay]() {
			if (_hud != nullptr) {
				_hud->BeginFadeOut((float)fadeOutDelay);
			}

#if defined(WITH_AUDIO)
			if (_sugarRushMusic != nullptr) {
				_sugarRushMusic->Stop();
				_sugarRushMusic = nullptr;
			}
			if (_music != nullptr) {
				_music->Stop();
				_music = nullptr;
			}
#endif
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPlaySfx(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t actorId = packet.ReadVariableUint32();
		SfxFlags flags = (SfxFlags)packet.ReadValue<std::uint8_t>();
		float gain = halfToFloat(packet.ReadValueAsLE<std::uint16_t>());
		float pitch = halfToFloat(packet.ReadValueAsLE<std::uint16_t>());
		std::uint32_t identifierLength = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(identifierLength > 128) {
			// Refuse an implausibly long (attacker-controlled) length before allocating a buffer for it
			LOGW("[MP] ServerPacketType::PlaySfx - Malformed packet");
			return true;
		}
		String identifier = ReadString(packet, identifierLength);

		// TODO: Use only lock here
		InvokeAsync([this, actorId, flags, gain, pitch, identifier = Death::move(identifier)]() {
			std::unique_lock lock(_lock);
			Actors::ActorBase* actor = FindSfxActor(actorId);
			if (actor == nullptr) {
				return;
			}

#if defined(WITH_AUDIO)
			if ((flags & SfxFlags::Exclusive) == SfxFlags::Exclusive) {
				StopTrackedSfx(actorId, identifier);
				// The flags go along for the looping, nothing is sent from a client
				auto player = actor->PlaySfx(identifier, gain, pitch, flags);
				if (player != nullptr) {
					_trackedSfx.push_back(TrackedSfx{actorId, String(identifier), Death::move(player)});
				}
				return;
			}
#endif
			actor->PlaySfx(identifier, gain, pitch);
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketStopSfx(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t actorId = packet.ReadVariableUint32();
		std::uint32_t identifierLength = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(identifierLength > 128) {
			LOGW("[MP] ServerPacketType::StopSfx - Malformed packet");
			return true;
		}
		String identifier = ReadString(packet, identifierLength);

		InvokeAsync([this, actorId, identifier = Death::move(identifier)]() {
			StopTrackedSfx(actorId, identifier);
		});
		return true;
	}

	Actors::ActorBase* MpLevelHandler::FindSfxActor(std::uint32_t actorId)
	{
		// The caller holds `_lock`
		if (_lastSpawnedActorId == actorId) {
			return (!_players.empty() ? _players[0] : nullptr);
		}
		auto it = _remoteActors.find(actorId);
		return (it != _remoteActors.end() ? it->second.get() : nullptr);
	}

	void MpLevelHandler::StopTrackedSfx(std::uint32_t actorId, StringView identifier)
	{
#if defined(WITH_AUDIO)
		for (std::int32_t i = (std::int32_t)_trackedSfx.size() - 1; i >= 0; i--) {
			auto& sfx = _trackedSfx[i];
			if (sfx.ActorId == actorId && sfx.Identifier == identifier) {
				sfx.Player->Stop();
				_trackedSfx.eraseUnordered(i);
			}
		}
#endif
	}

	void MpLevelHandler::UpdateTrackedSfx()
	{
#if defined(WITH_AUDIO)
		if (_trackedSfx.empty()) {
			return;
		}

		std::unique_lock lock(_lock);
		for (std::int32_t i = (std::int32_t)_trackedSfx.size() - 1; i >= 0; i--) {
			auto& sfx = _trackedSfx[i];
			// An actor gone without a stop (destroyed, or the server's StopSfx lost to a level change) takes its
			// sound with it, otherwise a looping one would play forever
			Actors::ActorBase* actor = (sfx.Player->IsPlaying() ? FindSfxActor(sfx.ActorId) : nullptr);
			if (actor != nullptr) {
				Vector2f pos = actor->GetPos();
				sfx.Player->SetPosition(Vector3f(pos.X, pos.Y, 0.8f));
			} else {
				sfx.Player->Stop();
				_trackedSfx.eraseUnordered(i);
			}
		}
#endif
	}

	bool MpLevelHandler::HandleServerPacketPlayCommonSfx(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::int32_t posX = packet.ReadVariableInt32();
		std::int32_t posY = packet.ReadVariableInt32();
		float gain = halfToFloat(packet.ReadValueAsLE<std::uint16_t>());
		float pitch = halfToFloat(packet.ReadValueAsLE<std::uint16_t>());
		std::uint32_t identifierLength = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(identifierLength > 128) {
			// Refuse an implausibly long (attacker-controlled) length before allocating a buffer for it
			LOGW("[MP] ServerPacketType::PlayCommonSfx - Malformed packet");
			return true;
		}
		String identifier = ReadString(packet, identifierLength);

		// TODO: Use only lock here
		InvokeAsync([this, posX, posY, gain, pitch, identifier = Death::move(identifier)]() {
			std::unique_lock lock(_lock);
			PlayCommonSfx(identifier, Vector3f((float)posX, (float)posY, 0.0f), gain, pitch);
		});
		return true;
	}


	bool MpLevelHandler::HandleClientPacketScriptPacket(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
#if defined(WITH_ANGELSCRIPT)
		MemoryStream packet(data);
		std::uint32_t size = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(size > MaxScriptPacketSize || std::int64_t(size) > packet.GetSize() - packet.GetPosition()) {
			LOGD("[MP] ClientPacketType::ScriptPacket [{}] - Length out of bounds ({})", peer, size);
			return true;
		}
		// Also from a client still in the lobby, as JJ2+ has it (a script asks the server for its state when the level loads)
		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr) {
			return true;
		}

		if (_scripts != nullptr) {
			auto content = data.sliceSize(std::size_t(packet.GetPosition()), size);
			packet.Seek(size, SeekOrigin::Current);
			std::uint32_t moduleID = (packet.GetPosition() < packet.GetSize() ? packet.ReadVariableUint32() : 0);
			_scripts->OnReceivePacket(std::int32_t(peerDesc->ClientID), moduleID, content);
		}
#endif
		return true;
	}

	bool MpLevelHandler::HandleServerPacketScriptPacket(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
#if defined(WITH_ANGELSCRIPT)
		MemoryStream packet(data);
		std::int32_t fromClientID = packet.ReadValueAsLE<std::int32_t>();
		std::uint32_t size = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(size > MaxScriptPacketSize || std::int64_t(size) > packet.GetSize() - packet.GetPosition()) {
			LOGD("[MP] ServerPacketType::ScriptPacket - Length out of bounds ({})", size);
			return true;
		}

		String bytes = ReadString(packet, size);
		std::uint32_t moduleID = (packet.GetPosition() < packet.GetSize() ? packet.ReadVariableUint32() : 0);
		InvokeAsync([this, fromClientID, moduleID, bytes = Death::move(bytes)]() {
			if (_scripts != nullptr) {
				_scripts->OnReceivePacket(fromClientID, moduleID, arrayView(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
			}
		});
#endif
		return true;
	}

	Actors::ActorBase* MpLevelHandler::GetRemotePlayerActor(std::uint32_t playerIndex) const
	{
		if (_isServer) {
			return nullptr;
		}
		auto nameIt = _playerNames.find(playerIndex);
		if (nameIt == _playerNames.end() || nameIt->second.IsSpectating) {
			return nullptr;
		}
		auto it = _remoteActors.find(playerIndex);
		return (it != _remoteActors.end() ? it->second.get() : nullptr);
	}

	const MpLevelHandler::PlayerName* MpLevelHandler::GetRemotePlayerInfo(std::uint32_t playerIndex) const
	{
		auto it = _playerNames.find(playerIndex);
		return (!_isServer && it != _playerNames.end() ? &it->second : nullptr);
	}

	bool MpLevelHandler::IsCarryingFlag(std::uint32_t playerIndex) const
	{
		for (const auto& flag : _ctfFlagStates) {
			if (flag.State == (std::uint8_t)CtfFlagState::Carried && flag.CarrierActorId == playerIndex) {
				return true;
			}
		}
		return false;
	}

#if defined(WITH_ANGELSCRIPT)
	static void WriteScriptedFire(MemoryStream& packet, const Scripting::ScriptedFire& fire)
	{
		packet.WriteValue<std::uint8_t>((std::uint8_t)fire.Weapon);
		packet.WriteValue<std::uint8_t>(fire.Upgrades);
		packet.WriteValueAsLE<std::uint16_t>(fire.Sequence);
		packet.WriteValue<std::uint8_t>((std::uint8_t)fire.Flags);
		packet.WriteValue<std::uint8_t>(fire.FastFire);
		packet.WriteValueAsLE<float>(fire.AimAngle);
		packet.WriteValueAsLE<float>(fire.OwnerPos.X);
		packet.WriteValueAsLE<float>(fire.OwnerPos.Y);
		packet.WriteValueAsLE<float>(fire.OwnerSpeed.X);
		packet.WriteValueAsLE<float>(fire.OwnerSpeed.Y);
		packet.WriteVariableInt32(fire.InitialPos.X);
		packet.WriteVariableInt32(fire.InitialPos.Y);
		packet.WriteVariableInt32(fire.InitialPos.Z);
		packet.WriteValueAsLE<float>(fire.GunspotPos.X);
		packet.WriteValueAsLE<float>(fire.GunspotPos.Y);
		packet.WriteValueAsLE<float>(fire.Angle);
	}

	static bool ReadScriptedFire(MemoryStream& packet, Scripting::ScriptedFire& fire)
	{
		fire.Weapon = (WeaponType)packet.ReadValue<std::uint8_t>();
		fire.Upgrades = packet.ReadValue<std::uint8_t>();
		fire.Sequence = packet.ReadValueAsLE<std::uint16_t>();
		fire.Flags = (Scripting::ScriptedFire::FlagsType)packet.ReadValue<std::uint8_t>();
		fire.FastFire = packet.ReadValue<std::uint8_t>();
		fire.AimAngle = packet.ReadValueAsLE<float>();
		fire.OwnerPos.X = packet.ReadValueAsLE<float>();
		fire.OwnerPos.Y = packet.ReadValueAsLE<float>();
		fire.OwnerSpeed.X = packet.ReadValueAsLE<float>();
		fire.OwnerSpeed.Y = packet.ReadValueAsLE<float>();
		fire.InitialPos.X = packet.ReadVariableInt32();
		fire.InitialPos.Y = packet.ReadVariableInt32();
		fire.InitialPos.Z = packet.ReadVariableInt32();
		fire.GunspotPos.X = packet.ReadValueAsLE<float>();
		fire.GunspotPos.Y = packet.ReadValueAsLE<float>();
		fire.Angle = packet.ReadValueAsLE<float>();
		// Nothing a client made up may get through as a number that isn't one
		return (fire.Weapon < WeaponType::Count && isFinite(fire.AimAngle) && isFinite(fire.OwnerPos.X) && isFinite(fire.OwnerPos.Y) &&
			isFinite(fire.OwnerSpeed.X) && isFinite(fire.OwnerSpeed.Y) && isFinite(fire.GunspotPos.X) &&
			isFinite(fire.GunspotPos.Y) && isFinite(fire.Angle) && packet.GetPosition() <= packet.GetSize());
	}

	void MpLevelHandler::HandleScriptedFire(Actors::Player* player, const Scripting::ScriptedFire& fire, bool fromBehavior)
	{
		if (_isLocalSession || player == nullptr) {
			return;
		}

		if (!_isServer) {
			// Only the player of this client, a behavior of an object runs on the server as well and fires there
			if (!IsLocalPlayer(player) || fromBehavior) {
				return;
			}
			SendLocalPlayerState();
			MemoryStream packet(48);
			WriteScriptedFire(packet, fire);
			_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::PlayerScriptedFire, packet);
			return;
		}

		// The client of the player ran the same behavior and fired the bullets itself
		const Peer* except = nullptr;
		Peer ownerPeer;
		if (fromBehavior && !IsLocalPlayer(player)) {
			if (auto peerDesc = static_cast<MpPlayer*>(player)->GetPeerDescriptor()) {
				ownerPeer = peerDesc->RemotePeer;
				except = &ownerPeer;
			}
		}
		BroadcastScriptedFire(player->GetPlayerIndex(), fire, except);
	}

	void MpLevelHandler::BroadcastScriptedFire(std::uint32_t playerIndex, const Scripting::ScriptedFire& fire, const Peer* except)
	{
		MemoryStream packet(52);
		packet.WriteVariableUint32(playerIndex);
		WriteScriptedFire(packet, fire);
		_networkManager->SendTo([this, except](const Peer& peer) {
			if (except != nullptr && peer == *except) {
				return false;
			}
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerScriptedFire, packet);
	}
#endif

	bool MpLevelHandler::HandleClientPacketPlayerScriptedFire(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
#if defined(WITH_ANGELSCRIPT)
		MemoryStream packet(data);
		Scripting::ScriptedFire fire = {};
		if (!ReadScriptedFire(packet, fire)) {
			LOGD("[MP] ClientPacketType::PlayerScriptedFire [{}] - Malformed packet", peer);
			return true;
		}

		// How far from where the player is here it may have fired, the client is ahead by the delay of the network
		constexpr float MaxOwnerDistance = 192.0f;
		constexpr float MaxGunspotDistance = 64.0f;
		constexpr float MaxOwnerSpeed = 32.0f;
		// The bullets a client may fire at once and how many more each second, more than a script fires in a tick
		constexpr float BudgetMax = 48.0f;
		constexpr float BudgetPerSecond = 140.0f;

		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if (_scripts == nullptr || peerDesc == nullptr || peerDesc->Player == nullptr) {
			return true;
		}
		MpPlayer* player = peerDesc->Player;
		if (player->_health <= 0 || player->_playerType == PlayerType::Spectate || player->_frozenTimeLeft > 0.0f ||
			(fire.OwnerPos - player->_pos).Length() > MaxOwnerDistance) {
			LOGD("[MP] ClientPacketType::PlayerScriptedFire [{}] - Rejected for player {}", peer, player->GetPlayerIndex());
			return true;
		}

		auto [budgetIt, added] = _scriptedFireBudgets.try_emplace(player->GetPlayerIndex(), ScriptedFireBudget{BudgetMax, _elapsedFrames});
		ScriptedFireBudget& budget = budgetIt->second;
		budget.Tokens = std::min(BudgetMax, budget.Tokens + std::max(_elapsedFrames - budget.LastFrame, 0.0f) * BudgetPerSecond / FrameTimer::FramesPerSecond);
		budget.LastFrame = _elapsedFrames;
		if (budget.Tokens < 1.0f) {
			LOGD("[MP] ClientPacketType::PlayerScriptedFire [{}] - Too many bullets of player {}", peer, player->GetPlayerIndex());
			return true;
		}
		budget.Tokens -= 1.0f;

		std::int32_t weaponIndex = std::int32_t(fire.Weapon);
		if (!GetWeaponDefinition(fire.Weapon).Options.Allowed) {
			return true;
		}
		// Only a script decides whether its shots need ammo, so the client can't claim it for a script that never fires any
		bool fromScript = ((fire.Flags & Scripting::ScriptedFire::FlagsType::FromScript) == Scripting::ScriptedFire::FlagsType::FromScript &&
			_scripts->IsFiringBullets());
		bool depleteAmmo = (!fromScript || (fire.Flags & Scripting::ScriptedFire::FlagsType::DepleteAmmo) == Scripting::ScriptedFire::FlagsType::DepleteAmmo);
		bool requireAmmo = (!fromScript || (fire.Flags & Scripting::ScriptedFire::FlagsType::RequireAmmo) == Scripting::ScriptedFire::FlagsType::RequireAmmo);
		auto& ammo = player->_inventory.WeaponAmmo[weaponIndex];
		bool infinite = (fire.Weapon == WeaponType::Blaster || ammo == UINT16_MAX);
		if (requireAmmo && !infinite && ammo == 0) {
			return true;
		}
		// The upgrades as the server knows them
		fire.Upgrades = player->_inventory.WeaponUpgrades[weaponIndex];

		if ((fire.Flags & Scripting::ScriptedFire::FlagsType::Native) == Scripting::ScriptedFire::FlagsType::Native) {
			// A weapon of the game `fireBullet()` fired there, the shots come to the client as the server's objects
			if (fromScript) {
				_scripts->FireNativeBulletOfClient(player, fire);
			}
			return true;
		}
		if (!_scripts->IsScriptedWeapon(fire.Weapon)) {
			return true;
		}
		if ((fire.GunspotPos - fire.OwnerPos).Length() > MaxGunspotDistance) {
			fire.GunspotPos = fire.OwnerPos;
		}
		if ((Vector2f(float(fire.InitialPos.X), float(fire.InitialPos.Y)) - fire.OwnerPos).Length() > MaxGunspotDistance) {
			fire.InitialPos.X = std::int32_t(fire.OwnerPos.X);
			fire.InitialPos.Y = std::int32_t(fire.OwnerPos.Y);
		}
		fire.OwnerSpeed.X = std::clamp(fire.OwnerSpeed.X, -MaxOwnerSpeed, MaxOwnerSpeed);
		fire.OwnerSpeed.Y = std::clamp(fire.OwnerSpeed.Y, -MaxOwnerSpeed, MaxOwnerSpeed);

		// The client spent the ammo already, the same is spent here (see Player::FireCurrentWeapon())
		if (depleteAmmo && !infinite) {
			ammo -= std::min<std::uint16_t>(ammo, fromScript ? GetWeaponDefinition(fire.Weapon).Options.GetAmmoCost() : player->GetScriptedAmmoCost(fire.Weapon, fire.OwnerSpeed.Y));
			if (ammo == 0) {
				player->_inventory.WeaponUpgrades[weaponIndex] &= ~0x01;
			}
		}

		// What they hit is what the client reports (see HandleClientPacketPlayerScriptedHit())
		_scripts->FireScriptedBullets(player->shared_from_this(), _scripts->GetScriptPlayerID(player), fire, false, true);
		BroadcastScriptedFire(player->GetPlayerIndex(), fire, &peer);
#endif
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPlayerScriptedFire(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
#if defined(WITH_ANGELSCRIPT)
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		Scripting::ScriptedFire fire = {};
		if (!ReadScriptedFire(packet, fire)) {
			LOGD("[MP] ServerPacketType::PlayerScriptedFire - Malformed packet");
			return true;
		}

		InvokeAsync([this, playerIndex, fire]() {
			if (_scripts == nullptr) {
				return;
			}
			// The bullets only show here, the server's ones hurt
			std::shared_ptr<Actors::ActorBase> owner;
			if (playerIndex == _lastSpawnedActorId) {
				// A script of the server fired them for the player of this client
				if (!_players.empty()) {
					owner = _players[0]->shared_from_this();
				}
			} else if (Actors::ActorBase* actor = GetRemotePlayerActor(playerIndex)) {
				owner = actor->shared_from_this();
			}
			if (owner != nullptr) {
				_scripts->FireScriptedBullets(owner, std::int32_t(playerIndex), fire, true);
			}
		});
#endif
		return true;
	}

	bool MpLevelHandler::HandleServerPacketUpdateObjectDraws(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
#if defined(WITH_ANGELSCRIPT)
		constexpr std::uint32_t MaxObjects = 4096;
		constexpr std::uint32_t MaxDrawsSize = 65536;
		constexpr std::size_t MaxTotalSize = 4 * 1024 * 1024;

		struct Entry {
			std::uint32_t ActorID;
			String Data;
		};

		MemoryStream packetCompressed(data);
		DeflateStream packet(packetCompressed);
		std::uint32_t now = packet.ReadVariableUint32();
		std::uint32_t count = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(count > MaxObjects) {
			LOGW("[MP] ServerPacketType::UpdateObjectDraws - Malformed packet");
			return true;
		}

		SmallVector<Entry, 0> entries;
		entries.reserve(count);
		std::size_t totalSize = 0;
		for (std::uint32_t i = 0; i < count; i++) {
			std::uint32_t actorId = packet.ReadVariableUint32();
			std::uint32_t size = packet.ReadVariableUint32();
			totalSize += size;
			if DEATH_UNLIKELY(size > MaxDrawsSize || totalSize > MaxTotalSize) {
				LOGW("[MP] ServerPacketType::UpdateObjectDraws - Malformed packet");
				return true;
			}
			String bytes{NoInit, size};
			if DEATH_UNLIKELY(packet.Read(bytes.data(), size) != std::int64_t(size)) {
				LOGW("[MP] ServerPacketType::UpdateObjectDraws - Malformed packet");
				return true;
			}
			entries.push_back({ actorId, Death::move(bytes) });
		}

		InvokeAsync([this, now, entries = Death::move(entries)]() mutable {
			// An older update arriving late would show what the object drew before
			if (_scripts == nullptr || std::int32_t(now - _lastObjectDrawsUpdate) < 0) {
				return;
			}
			_lastObjectDrawsUpdate = now;
			SmallVector<std::shared_ptr<Actors::ActorBase>, 0> actors(entries.size());
			{
				std::unique_lock lock(_lock);
				for (std::size_t i = 0; i < entries.size(); i++) {
					auto it = _remoteActors.find(entries[i].ActorID);
					if (it != _remoteActors.end()) {
						actors[i] = it->second;
					}
				}
			}
			for (std::size_t i = 0; i < entries.size(); i++) {
				if (actors[i] == nullptr) {
					continue;
				}
				MemoryStream src(arrayView(reinterpret_cast<const std::uint8_t*>(entries[i].Data.data()), entries[i].Data.size()));
				if (_scripts->SetRemoteObjectDraws(entries[i].ActorID, actors[i], src)) {
					// Its sprite may be hidden, what's drawn by it moves smoothly anyway
					if (auto* remoteActor = runtime_cast<RemoteActor>(actors[i].get())) {
						remoteActor->SetAlwaysInterpolated(true);
					}
				}
			}
		});
#endif
		return true;
	}

	void MpLevelHandler::SendScriptEffect(Vector2f pos, ArrayView<const std::uint8_t> data, Actors::Player* player)
	{
		if (!_isServer || _isLocalSession) {
			return;
		}
		MemoryStream packet(data.size());
		packet.Write(data.data(), (std::uint32_t)data.size());
		if (player != nullptr) {
			auto playerDesc = static_cast<MpPlayer*>(player)->GetPeerDescriptor();
			if (playerDesc->RemotePeer) {
				_networkManager->SendTo(playerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayScriptEffect, packet);
			}
			return;
		}
		_networkManager->SendTo([this, pos](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			if (peerDesc == nullptr || peerDesc->LevelState < PeerLevelState::LevelSynchronized) {
				return false;
			}
			// Only the clients that see it, a spectator may look anywhere
			bool isSpectating = ((peerDesc->IsSpectating & SpectateMode::Mask) != SpectateMode::None);
			return (isSpectating || IsRelevantToPeer(*peerDesc, pos));
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayScriptEffect, packet);
	}

	void MpLevelHandler::QueueScriptPlayerChange(Actors::Player* player, ArrayView<const std::uint8_t> change)
	{
		if (!_isServer || _isLocalSession || player == nullptr) {
			return;
		}
#if defined(WITH_ANGELSCRIPT)
		// Actions (sucker tubes) beyond this many in a frame are dropped
		constexpr std::size_t MaxChangesPerFrame = 64;

		if (change.empty() || change.size() > sizeof(ScriptPlayerChangeData::Bytes)) {
			return;
		}
		auto& pending = _pendingScriptPlayerChanges[player->GetPlayerIndex()];
		auto kind = Scripting::ScriptPlayerChange(change[0]);
		if (kind != Scripting::ScriptPlayerChange::SuckerTube) {
			// Only the last value of a property counts
			for (std::size_t i = 0; i < pending.Changes.size(); i++) {
				if (pending.Changes[i].Bytes[0] == change[0]) {
					pending.Changes.erase(pending.Changes.begin() + i);
					break;
				}
			}
		} else if (pending.Changes.size() >= MaxChangesPerFrame) {
			return;
		}
		auto& added = pending.Changes.emplace_back();
		added.Size = std::uint8_t(change.size());
		std::memcpy(added.Bytes, change.data(), change.size());
		if (kind == Scripting::ScriptPlayerChange::XPos || kind == Scripting::ScriptPlayerChange::YPos) {
			pending.MovesPlayer = true;
		}
#endif
	}

	void MpLevelHandler::FlushScriptPlayerChanges()
	{
		for (auto& [playerIndex, pending] : _pendingScriptPlayerChanges) {
			Actors::Player* player = nullptr;
			for (auto* p : _players) {
				if (std::uint32_t(p->GetPlayerIndex()) == playerIndex) {
					player = p;
					break;
				}
			}
			auto* mpPlayer = runtime_cast<MpPlayer>(player);
			auto peerDesc = (mpPlayer != nullptr ? mpPlayer->GetPeerDescriptor() : nullptr);
			if (peerDesc == nullptr || !peerDesc->RemotePeer) {
				continue;
			}
			if (pending.MovesPlayer && player->_health > 0) {
				// The updates of the client in flight still carry where it was, they'd take the player back
				SuspendPlayerUpdates(*peerDesc, player->_pos);
				peerDesc->AntiCheat.Movement.Reset(player->_pos, GetAntiCheatTimeMs());
			}
			MemoryStream packet(8 + pending.Changes.size() * sizeof(ScriptPlayerChangeData::Bytes));
			packet.WriteVariableUint32(playerIndex);
			packet.WriteVariableUint32((std::uint32_t)pending.Changes.size());
			for (const auto& change : pending.Changes) {
				packet.Write(change.Bytes, change.Size);
			}
			_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerApplyScriptChanges, packet);
		}
		_pendingScriptPlayerChanges.clear();
	}

	bool MpLevelHandler::HandleServerPacketPlayerApplyScriptChanges(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
#if defined(WITH_ANGELSCRIPT)
		constexpr std::size_t MaxSize = 4096;
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(_lastSpawnedActorId != playerIndex || data.size() > MaxSize) {
			return true;
		}
		std::size_t offset = std::size_t(packet.GetPosition());
		String bytes{NoInit, data.size() - offset};
		std::memcpy(bytes.data(), data.data() + offset, bytes.size());
		InvokeAsync([this, bytes = Death::move(bytes)]() {
			if (_scripts == nullptr || _players.empty()) {
				return;
			}
			MemoryStream src(arrayView(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
			if (!_scripts->ApplyRemotePlayerChanges(src)) {
				return;
			}
			// The server waits for it as for a warp (see FlushScriptPlayerChanges())
			SendPlayerAckWarped(_players[0]->_pos, _players[0]->_speed);
		});
#endif
		return true;
	}

	bool MpLevelHandler::GetRemoteObjectId(Actors::ActorBase* actor, std::uint32_t& actorId) const
	{
		if (_isServer || actor == nullptr) {
			return false;
		}
		for (const auto& [id, remoteActor] : _remoteActors) {
			if (remoteActor.get() == actor) {
				// The server hits the players itself (see ScriptObjectHost::HitPlayersByFrame())
				if (_playerNames.contains(id)) {
					return false;
				}
				actorId = id;
				return true;
			}
		}
		return false;
	}

	void MpLevelHandler::SendScriptedHit(std::uint16_t sequence, std::int8_t slot, std::uint32_t actorId)
	{
		if (_isServer) {
			return;
		}
		MemoryStream packet(12);
		packet.WriteValueAsLE<std::uint16_t>(sequence);
		packet.WriteValue<std::int8_t>(slot);
		packet.WriteVariableUint32(actorId);
		_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::PlayerScriptedHit, packet);
	}

	bool MpLevelHandler::HandleClientPacketPlayerScriptedHit(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
#if defined(WITH_ANGELSCRIPT)
		MemoryStream packet(data);
		std::uint16_t sequence = packet.ReadValueAsLE<std::uint16_t>();
		std::int8_t slot = packet.ReadValue<std::int8_t>();
		std::uint32_t actorId = packet.ReadVariableUint32();

		// How far from the bullet here the object may be, the client saw it where it was a moment ago
		constexpr float MaxHitDistance = 224.0f;

		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if (_scripts == nullptr || peerDesc == nullptr || peerDesc->Player == nullptr || peerDesc->Player->_health <= 0) {
			return true;
		}
		Actors::ActorBase* target = nullptr;
		{
			std::unique_lock lock(_lock);
			for (const auto& [actor, info] : _remotingActors) {
				if (info.ActorID == actorId) {
					target = actor;
					break;
				}
			}
		}
		if (target == nullptr || runtime_cast<Actors::Player>(target) != nullptr) {
			return true;
		}
		if (!_scripts->ApplyClientHit(peerDesc->Player, sequence, slot, target, MaxHitDistance)) {
			LOGD("[MP] ClientPacketType::PlayerScriptedHit [{}] - Rejected hit of actor {}", peer, actorId);
		}
#endif
		return true;
	}

	void MpLevelHandler::SendLocalPlayerState()
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts == nullptr) {
			return;
		}
		MemoryStream packet(64);
		if (_scripts->WriteLocalPlayerState(packet)) {
			_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::PlayerScriptState, packet);
		}
#endif
	}

	bool MpLevelHandler::HandleClientPacketPlayerScriptState(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
#if defined(WITH_ANGELSCRIPT)
		constexpr std::size_t MaxSize = 1024;
		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if (_scripts != nullptr && peerDesc != nullptr && peerDesc->Player != nullptr && data.size() <= MaxSize) {
			MemoryStream packet(data);
			_scripts->ApplyClientPlayerState(peerDesc->Player, packet);
		}
#endif
		return true;
	}

	bool MpLevelHandler::SetPlayerAttacker(Actors::Player* victim, Actors::Player* attacker)
	{
		if (!_isServer || !CanPlayerDamagePlayer(victim, attacker)) {
			return false;
		}
		// As a hit by a shot, see PlayerOnServer::OnHandleCollision()
		auto* mpVictim = static_cast<PlayerOnServer*>(victim);
		mpVictim->_lastAttacker = attacker->shared_from_this();
		mpVictim->_lastAttackerTimeout = 300.0f;
		return true;
	}

	void MpLevelHandler::SendPlayerStopScriptedBullet(std::int32_t ownerID, std::uint16_t sequence, std::int8_t slot, Vector2f pos)
	{
		if (!_isServer || _isLocalSession || ownerID < 0) {
			return;
		}
		MemoryStream packet(20);
		packet.WriteVariableUint32(std::uint32_t(ownerID));
		packet.WriteValueAsLE<std::uint16_t>(sequence);
		packet.WriteValue<std::int8_t>(slot);
		packet.WriteVariableInt32(std::int32_t(pos.X * 512.0f));
		packet.WriteVariableInt32(std::int32_t(pos.Y * 512.0f));
		_networkManager->SendTo([this](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerStopScriptedBullet, packet);
	}

	bool MpLevelHandler::HandleServerPacketPlayerStopScriptedBullet(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
#if defined(WITH_ANGELSCRIPT)
		MemoryStream packet(data);
		std::uint32_t ownerID = packet.ReadVariableUint32();
		std::uint16_t sequence = packet.ReadValueAsLE<std::uint16_t>();
		std::int8_t slot = packet.ReadValue<std::int8_t>();
		float posX = packet.ReadVariableInt32() / 512.0f;
		float posY = packet.ReadVariableInt32() / 512.0f;
		if (packet.GetPosition() > packet.GetSize() || ownerID > INT32_MAX) {
			LOGD("[MP] ServerPacketType::PlayerStopScriptedBullet - Malformed packet");
			return true;
		}

		InvokeAsync([this, ownerID, sequence, slot, posX, posY]() {
			if (_scripts != nullptr) {
				_scripts->StopBulletReplica(std::int32_t(ownerID), sequence, slot, Vector2f(posX, posY));
			}
		});
#endif
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPlayScriptEffect(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
#if defined(WITH_ANGELSCRIPT)
		constexpr std::size_t MaxSize = 256;
		if DEATH_UNLIKELY(data.size() > MaxSize) {
			return true;
		}
		String bytes{NoInit, data.size()};
		std::memcpy(bytes.data(), data.data(), data.size());
		InvokeAsync([this, bytes = Death::move(bytes)]() {
			if (_scripts != nullptr) {
				MemoryStream src(arrayView(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
				_scripts->PlayRemoteEffect(src);
			}
		});
#endif
		return true;
	}

	bool MpLevelHandler::HandleServerPacketChatMessage(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		UI::MessageLevel level = (UI::MessageLevel)packet.ReadValue<std::uint8_t>();

		std::uint32_t messageLength = packet.ReadVariableUint32();
		if (messageLength == 0 || messageLength > 1024) {
			LOGD("[MP] ServerPacketType::ChatMessage - Length out of bounds ({})", messageLength);
			return true;
		}

		String message = ReadString(packet, messageLength);

		if (level == UI::MessageLevel::Chat && playerIndex == _lastSpawnedActorId) {
			level = UI::MessageLevel::Echo;
		}

		// What a player said follows the name, other messages have no such part
		std::uint32_t nameLength = 0, clientID = 0;
		if (packet.GetPosition() < packet.GetSize()) {
			nameLength = packet.ReadVariableUint32();
			clientID = packet.ReadVariableUint32();
		}

		InvokeAsync([this, level, nameLength, clientID, message = Death::move(message)]() mutable {
#if defined(WITH_ANGELSCRIPT)
			if (_scripts != nullptr && nameLength > 0 && nameLength < message.size()) {
				_scripts->OnChat(std::int32_t(clientID), NetworkManager::SanitizeText(message.exceptPrefix(nameLength)));
			}
#endif
			_console->WriteLine(level, Death::move(message));
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketServerMessage(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		ServerMessageDisplay display;
		UI::MessageLevel level;
		ServerMessage message;
		if DEATH_UNLIKELY(!ReadServerMessage(packet, display, level, message)) {
			LOGW("[MP] ServerPacketType::ServerMessage - Malformed packet");
			return true;
		}

		LOGD("[MP] ServerPacketType::ServerMessage - type: {}, display: {}, args: {}", (std::uint32_t)message.Type,
			(std::uint32_t)display, (std::uint32_t)message.Args.size());

		InvokeAsync([this, display, level, message = Death::move(message)]() {
			// A message of a newer server this client doesn't know is skipped
			String text = FormatServerMessage(message);
			if (text.empty()) {
				return;
			}
			if (display == ServerMessageDisplay::Alert) {
				if (_hud != nullptr) {
					_hud->ShowLevelText(text);
				}
			} else {
				_console->WriteLine(level, Death::move(text));
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketSyncTileMap(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		LOGD("[MP] ServerPacketType::SyncTileMap");

		// The packet buffer is freed once this returns and the tilemap is read by the renderer/simulation on
		// the main thread, so copy the payload and re-initialize there rather than on the network thread.
		Array<std::uint8_t> buffer{NoInit, data.size()};
		if (data.size() > 0) {
			std::memcpy(buffer.data(), data.data(), data.size());
		}

		InvokeAsync([this, buffer = Death::move(buffer)]() {
			if (auto* tileMap = TileMap()) {
				MemoryStream packet(buffer);
				if (!tileMap->InitializeFromStream(packet)) {
					// Checked, the state comes from the server; nothing was applied
					LOGW("[MP] Tile map state from the server doesn't fit the level");
				}
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketSetTrigger(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint8_t triggerId = packet.ReadValue<std::uint8_t>();
		bool newState = (bool)packet.ReadValue<std::uint8_t>();

		LOGD("[MP] ServerPacketType::SetTrigger - id: {}, state: {}", triggerId, newState);

		InvokeAsync([this, triggerId, newState]() {
			_serverTriggers.push_back({ triggerId, newState });
			ApplyServerTriggers();
		});
		return true;
	}

	void MpLevelHandler::ApplyServerTriggers()
	{
		if (_serverTriggers.empty()) {
			return;
		}

		// A script on the server can turn a trigger off right after it's turned on, and both changes can come in the same frame.
		// The script here has to see each of them for at least one tick, otherwise it would do something else than the server.
#if defined(WITH_ANGELSCRIPT)
		std::int32_t nextTick = (_scripts != nullptr ? _scripts->GetNextTick() : -1);
#else
		constexpr std::int32_t nextTick = -1;
#endif
		if (_serverTriggersTick != nextTick || nextTick < 0) {
			_serverTriggersTick = nextTick;
			_serverTriggersInTick = 0;
		}
		std::size_t count = 0;
		for (std::pair<std::uint8_t, bool> trigger : _serverTriggers) {
			std::uint32_t mask = (trigger.first < Tiles::TileMap::TriggerCount && nextTick >= 0 ? (1u << trigger.first) : 0u);
			if ((_serverTriggersInTick & mask) != 0) {
				_serverTriggers[count++] = trigger;
				continue;
			}
			_serverTriggersInTick |= mask;
			TileMap()->SetTrigger(trigger.first, trigger.second);
		}
		_serverTriggers.resize(count);
	}

	bool MpLevelHandler::HandleServerPacketAdvanceTileAnimation(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::int32_t tx = packet.ReadVariableInt32();
		std::int32_t ty = packet.ReadVariableInt32();
		std::int32_t frameIndex = packet.ReadVariableInt32();

		LOGD("[MP] ServerPacketType::AdvanceTileAnimation - tx: {}, ty: {}, frame: {}", tx, ty, frameIndex);

		InvokeAsync([this, tx, ty, frameIndex]() {
			std::int32_t currentIndex = TileMap()->GetDestructibleTileFrame(tx, ty);
			if (currentIndex >= 0 && currentIndex < frameIndex) {
				TileMap()->AdvanceDestructibleTileAnimation(tx, ty, frameIndex - currentIndex);
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketCreateDebris(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		// More than any object breaks into
		constexpr std::int32_t MaxSpriteDebris = 256;

		MemoryStream packet(data);
		std::uint8_t effect = packet.ReadValue<std::uint8_t>();
		std::uint32_t actorId = packet.ReadVariableUint32();

		LOGD("[MP] ServerPacketType::CreateDebris - effect: {}, actorId: {}", effect, actorId);

		if (effect == UINT8_MAX) {
			AnimState state = (AnimState)packet.ReadVariableUint32();
			std::int32_t count = std::clamp<std::int32_t>(packet.ReadVariableInt32(), 0, MaxSpriteDebris);
			// A server of an older version doesn't send the elasticity, the debris bounces as it used to then
			float elasticity = 0.8f;
			if (packet.GetSize() - packet.GetPosition() >= std::int64_t(sizeof(float))) {
				float value = packet.ReadValueAsLE<float>();
				if (isFinite(value)) {
					elasticity = std::clamp(value, 0.0f, 1.0f);
				}
			}
			bool vanishAtRest = (packet.GetSize() - packet.GetPosition() >= 1 && packet.ReadValue<std::uint8_t>() != 0);

			InvokeAsync([this, actorId, state, count, elasticity, vanishAtRest]() {
				std::unique_lock lock(_lock);
				auto it = _remoteActors.find(actorId);
				if DEATH_LIKELY(it != _remoteActors.end()) {
					it->second->CreateSpriteDebris(state, count, elasticity, vanishAtRest);
				} else {
					LOGD("[MP] ServerPacketType::CreateDebris - actorId: {} - Actor not found", actorId);
				}
			});
		} else {
			float x = packet.ReadVariableInt32() * 0.01f;
			float y = packet.ReadVariableInt32() * 0.01f;

			InvokeAsync([this, actorId, effect, x, y]() {
				std::unique_lock lock(_lock);
				auto it = _remoteActors.find(actorId);
				if DEATH_LIKELY(it != _remoteActors.end()) {
					it->second->CreateParticleDebrisOnPerish((Actors::ParticleDebrisEffect)effect, Vector2f(x, y));
				} else {
					LOGD("[MP] ServerPacketType::CreateDebris - actorId: {} - Actor not found", actorId);
				}
			});
		}
		return true;
	}

	bool MpLevelHandler::HandleServerPacketCreateEffect(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint8_t kind = packet.ReadValue<std::uint8_t>();
		std::uint8_t look = packet.ReadValue<std::uint8_t>();
		std::uint32_t depth = packet.ReadVariableUint32();
		float x = packet.ReadVariableInt32() * 0.1f;
		float y = packet.ReadVariableInt32() * 0.1f;
		float angleIn = packet.ReadValueAsLE<std::uint16_t>() * (fTwoPi / 65535.0f);
		float angleOut = packet.ReadValueAsLE<std::uint16_t>() * (fTwoPi / 65535.0f);
		float scale = packet.ReadValue<std::uint8_t>() / 64.0f;
		// See HandleCreateEffect(), 0 without an actor
		std::uint32_t anchor = packet.ReadVariableUint32();

		if (kind > (std::uint8_t)Effects::EffectKind::MuzzleSmoke || look >= (std::uint8_t)Effects::EffectLook::Count) {
			LOGD("[MP] ServerPacketType::CreateEffect - Unknown kind {} or look {}", kind, look);
			return true;
		}

		InvokeAsync([this, kind, look, depth, x, y, angleIn, angleOut, scale, anchor]() {
			Effects::EffectEvent e;
			e.Kind = (Effects::EffectKind)kind;
			e.Look = (Effects::EffectLook)look;
			e.Depth = (std::uint16_t)std::min<std::uint32_t>(depth, UINT16_MAX);
			e.Pos = Vector2f(x, y);
			e.AngleIn = angleIn;
			e.AngleOut = angleOut;
			e.Scale = scale;
			e.Anchor = nullptr;
			std::uint32_t anchorActorId = anchor - 1;
			if (anchor != 0) {
				// The position is relative to the actor it stays on
				std::unique_lock lock(_lock);
				auto it = _remoteActors.find(anchorActorId);
				if (it == _remoteActors.end() || it->second == nullptr) {
					return;
				}
				e.Anchor = it->second.get();
				e.Pos += e.Anchor->GetPos();
			}
			LevelHandler::HandleCreateEffect(e);
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketCreateControllablePlayer(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		PlayerType playerType = (PlayerType)packet.ReadValue<std::uint8_t>();
		std::int32_t health = packet.ReadVariableInt32();
		std::uint8_t flags = packet.ReadValue<std::uint8_t>();
		std::uint8_t teamId = packet.ReadValue<std::uint8_t>();
		std::int32_t posX = packet.ReadVariableInt32();
		std::int32_t posY = packet.ReadVariableInt32();
		bool hasCarryOver = (packet.ReadValue<std::uint8_t>() != 0);
		PlayerCarryOver carryOver{};
		if (hasCarryOver) {
			carryOver = ReadCarryOver(packet, playerType);
		}

		LOGI("[MP] ServerPacketType::CreateControllablePlayer - playerIndex: {}, playerType: {}, health: {}, flags: 0x{:.2x}, team: {}, x: {}, y: {}",
			playerIndex, playerType, health, flags, teamId, posX, posY);

		_lastSpawnedActorId = playerIndex;

		InvokeAsync([this, playerType, health, flags, teamId, posX, posY, hasCarryOver, carryOver]() {
			if DEATH_UNLIKELY(!_players.empty()) {
				// The server destroys the previous one first, a client has only one player
				LOGW("[MP] ServerPacketType::CreateControllablePlayer - The player already exists");
				return;
			}

			auto peerDesc = _networkManager->GetPeerDescriptor(LocalPeer);
			// Stash the carried-over progression (online co-op level change / reconnect) on the descriptor
			// before activating the player, so MpPlayer::OnActivatedAsync applies it after the base reset
			// (with coroutines the base activation finishes asynchronously and would otherwise overwrite a
			// value applied here at the call site). RemotablePlayer clears the flag once it's applied.
			if (hasCarryOver) {
				peerDesc->CarryOver = carryOver;
				peerDesc->HasCarryOver = true;
			}
			// Assign the team before activating the player so the spawn-time recolor (GetEffectiveFurColor)
			// resolves the correct team color when team coloring is enabled
			peerDesc->Team = teamId;

			std::shared_ptr<Actors::Multiplayer::RemotablePlayer> player = std::make_shared<Actors::Multiplayer::RemotablePlayer>(peerDesc);
			std::uint8_t playerParams[2] = { (std::uint8_t)playerType, 0 };
			player->OnActivated(Actors::ActorActivationDetails(
				this,
				Vector3i(posX, posY, PlayerZ),
				playerParams
			));

			player->SetHealth(health);
			player->_controllable = (flags & 0x01) != 0;
			player->_controllableExternal = (flags & 0x02) != 0;

			peerDesc->LapStarted = TimeStamp::Now();
			// Spawning as a real player clears any stale spectate state on the client; a spectate spawn
			// sends a separate PlayerSetProperty::Spectate right after to set it back
			if (playerType != PlayerType::Spectate) {
				peerDesc->IsSpectating = SpectateMode::None;
			}

			Actors::Multiplayer::RemotablePlayer* ptr = player.get();
			_players.push_back(ptr);
			AddActor(player);
			AssignViewport(ptr);
			// TODO: Needed to drop and reinitialize newly assigned viewport, because it's called asynchronously, not from handler initialization
			CommitViewports();

			// TODO: Fade in should be skipped sometimes
			if ((flags & 0x10) == 0) {
				_hud->BeginFadeIn(false);
			}
			// The player starts without any keys on the server, so they're sent again, whatever they are
			_lastSentPressedActions = UINT64_MAX;
			if (!_checkpointCreated) {
				// The events aren't processed here, so the level begins with its first player
				_checkpointCreated = true;
#if defined(WITH_ANGELSCRIPT)
				if (_scripts != nullptr) {
					_scripts->OnLevelBegin();
				}
#endif
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketCreateRemoteActor(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t actorId = packet.ReadVariableUint32();
		std::uint8_t flags = packet.ReadValue<std::uint8_t>();
		std::int32_t posX = packet.ReadVariableInt32();
		std::int32_t posY = packet.ReadVariableInt32();
		std::int32_t posZ = packet.ReadVariableInt32();
		Actors::ActorState state = (Actors::ActorState)packet.ReadVariableUint32();
		std::uint32_t metadataLength = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(metadataLength > 512) {
			// Refuse an implausibly long (attacker-controlled) length before allocating a buffer for it
			LOGW("[MP] ServerPacketType::CreateRemoteActor - Malformed packet");
			return true;
		}
		String metadataPath = ReadString(packet, metadataLength);
		AnimState anim = (AnimState)packet.ReadVariableUint32();
		float rotation = packet.ReadValueAsLE<std::uint16_t>() * fRadAngle360 / UINT16_MAX;
		float scaleX = (float)Half{packet.ReadValueAsLE<std::uint16_t>()};
		float scaleY = (float)Half{packet.ReadValueAsLE<std::uint16_t>()};
		Actors::ActorRendererType rendererType = (Actors::ActorRendererType)packet.ReadValue<std::uint8_t>();
		std::uint8_t blendingPresetRaw = packet.ReadValue<std::uint8_t>();
		if DEATH_UNLIKELY(blendingPresetRaw > (std::uint8_t)DrawableNode::BlendingPreset::Multiply ||
			(!metadataPath.empty() && !Formats::LevelFile::IsSafeTileSetPath(metadataPath))) {
			LOGW("[MP] ServerPacketType::CreateRemoteActor - Malformed packet");
			return true;
		}
		auto blendingPreset = (DrawableNode::BlendingPreset)blendingPresetRaw;

		SmallVector<LightEmitter, MaxRemotedLights> lights;
		bool hasLightSwarm;
		if DEATH_UNLIKELY(!DecodeRemotedLights(packet, lights, hasLightSwarm)) {
			LOGW("[MP] ServerPacketType::CreateRemoteActor - Malformed packet");
			return true;
		}

		//LOGD("Remote actor {} created on [{};{}] with metadata \"{}\"", actorId, posX, posY, metadataPath);
		LOGD("[MP] ServerPacketType::CreateRemoteActor - actorId: {}, metadata: \"{}\", x: {}, y: {}", actorId, metadataPath, posX, posY);

		InvokeAsync([this, actorId, flags, posX, posY, posZ, state, metadataPath = Death::move(metadataPath), anim, rotation, scaleX, scaleY, rendererType, blendingPreset, lights = Death::move(lights), hasLightSwarm]() {
			{
				std::unique_lock lock(_lock);
				if (_remoteActors.contains(actorId)) {
					LOGW("[MP] ServerPacketType::CreateRemoteActor - Actor ({}) already exists", actorId);
					return;
				}
			}

			std::shared_ptr<Actors::Multiplayer::RemoteActor> remoteActor = Actors::Multiplayer::RemoteActor::Create(metadataPath);
			remoteActor->OnActivated(Actors::ActorActivationDetails(this, Vector3i(posX, posY, posZ)));

			// If this actor was already marked as a player with a custom color, apply it before assigning
			// metadata so the sprites load indexed and the palette is set. Team coloring may force a color
			// even when the player has none of their own.
			auto pnIt = _playerNames.find(actorId);
			if (pnIt != _playerNames.end()) {
				std::uint32_t furColor = ColorizeFurForTeam(pnIt->second.FurColor, pnIt->second.Team, pnIt->second.ModeFlags);
				if (furColor != 0) {
					remoteActor->SetPlayerColor(furColor);
				}
			}

			remoteActor->AssignMetadata(flags, state, metadataPath, anim, rotation, scaleX, scaleY, rendererType, blendingPreset);
			remoteActor->SyncLightsWithServer(lights, hasLightSwarm);
			if (!_delaysPackets) {
				remoteActor->ShowAsShot(metadataPath);
			}

			{
				std::unique_lock lock(_lock);
				_remoteActors[actorId] = remoteActor;
				// What the updates that came before it was made changed (see HandleServerPacketUpdateAllActors()), a few
				// updates old at most - an older one is of an actor gone before with the same ID
				constexpr std::uint32_t MaxPendingAge = 60;
				auto pendingIt = _pendingActorUpdates.find(actorId);
				if (pendingIt != _pendingActorUpdates.end()) {
					const PendingActorUpdate& pending = pendingIt->second;
					if (_lastUpdated - pending.Update <= MaxPendingAge) {
						if (pending.HasPosition) {
							remoteActor->SyncPositionWithServer(pending.Pos, _delaysPackets ? StateInterpolationBuffer::Now() : pending.SentTime);
						}
						if (pending.HasAnimation) {
							remoteActor->SyncAnimationWithServer(pending.Animation, (pending.Flags & 0x08) != 0);
						}
						if ((pending.Flags & 0x80) != 0) {
							remoteActor->SyncLightsWithServer(pending.Lights, pending.HasLightSwarm);
						}
						remoteActor->SyncMiscWithServer(pending.Flags);
					}
					_pendingActorUpdates.erase(pendingIt);
				}
			}
			if (_delaysPackets && !_playerNames.contains(actorId)) {
				// A shot would be drawn in front of the player who fired it. It's also hidden at first, and it would jump then
				remoteActor->SetAlwaysInterpolated(true);
				_delayedActors.push_back({ StateInterpolationBuffer::Now() + StateInterpolationBuffer::ServerDelay, remoteActor, false });
			} else {
				AddActor(remoteActor);
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketCreateMirroredActor(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t actorId = packet.ReadVariableUint32();
		EventType eventType = (EventType)packet.ReadVariableUint32();
		StaticArray<Events::EventSpawner::SpawnParamsSize, std::uint8_t> eventParams(NoInit);
		packet.Read(eventParams, Events::EventSpawner::SpawnParamsSize);
		Actors::ActorState actorFlags = (Actors::ActorState)packet.ReadVariableUint32();
		std::int32_t tileX = packet.ReadVariableInt32();
		std::int32_t tileY = packet.ReadVariableInt32();
		std::int32_t posZ = packet.ReadVariableInt32();

		LOGD("[MP] ServerPacketType::CreateMirroredActor - actorId: {}, event: {}, x: {}, y: {}", actorId, eventType, tileX * 32 + 16, tileY * 32 + 16);

		InvokeAsync([this, actorId, eventType, eventParams = Death::move(eventParams), actorFlags, tileX, tileY, posZ]() {
			{
				std::unique_lock lock(_lock);
				if (_remoteActors.contains(actorId)) {
					LOGW("[MP] ServerPacketType::CreateMirroredActor - Actor ({}) already exists", actorId);
					return;
				}
			}
			
			// The tile of an off-grid event lies past the bottom of the level, its object is at its own position
			Vector2i pos = (_eventMap != nullptr ? _eventMap->GetEventPosition(tileX, tileY) : Vector2i(tileX * 32 + 16, tileY * 32 + 16));
			std::shared_ptr<Actors::ActorBase> actor = _eventSpawner.SpawnEvent(eventType, eventParams.data(), actorFlags, Vector3i(pos.X, pos.Y, posZ));
			if DEATH_LIKELY(actor != nullptr) {
				{
					std::unique_lock lock(_lock);
					_remoteActors[actorId] = actor;
					// A mirrored actor runs itself, the updates of a remote actor aren't for it
					_pendingActorUpdates.erase(actorId);
				}
				AddActor(actor);
#if defined(WITH_ANGELSCRIPT)
				if (_scripts != nullptr) {
					_scripts->MarkMirrored(actor.get());
				}
#endif
			} else {
				LOGD("[MP] ServerPacketType::CreateMirroredActor - actorId: {} - Failed to create", actorId);
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketDestroyRemoteActor(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t actorId = packet.ReadVariableUint32();

		LOGD("[MP] ServerPacketType::DestroyRemoteActor - actorId: {}", actorId);

		InvokeAsync([this, actorId]() {
			std::unique_lock lock(_lock);
			_pendingActorUpdates.erase(actorId);
			if DEATH_UNLIKELY(actorId == _lastSpawnedActorId) {
				// Server requested to despawn controllable player
				if (!_players.empty()) {
					auto* player = _players[0];
#if defined(WITH_ANGELSCRIPT)
					if (_scripts != nullptr) {
						_scripts->OnPlayerRemoved(player);
					}
#endif
					player->SetState(Actors::ActorState::IsDestroyed, true);
					_players.eraseUnordered(0);

					UnassignViewport(player);
					CommitViewports();
				}
				return;
			}

			auto it = _remoteActors.find(actorId);
			if DEATH_LIKELY(it != _remoteActors.end()) {
				// If the local player was standing on this actor, stop carrying it before it's gone
				if (!_players.empty()) {
					_players[0]->CancelCarryingObject(it->second.get());
				}
				if (_delaysPackets && !_playerNames.contains(actorId)) {
					_delayedActors.push_back({ StateInterpolationBuffer::Now() + StateInterpolationBuffer::ServerDelay, it->second, true });
				} else {
					it->second->SetState(Actors::ActorState::IsDestroyed, true);
				}
				_remoteActors.erase(it);
				_playerNames.erase(actorId);
#if defined(WITH_ANGELSCRIPT)
				if (_scripts != nullptr) {
					_scripts->RemoveRemoteObjectDraws(actorId);
				}
#endif
			} else {
				LOGW("[MP] ServerPacketType::DestroyRemoteActor - actorId: {} - Actor not found", actorId);
				// Somebody who joined as a spectator has no actor here, the next player can get the same number
				_playerNames.erase(actorId);
			}
		});
		return true;
	}

	bool MpLevelHandler::ReadActorUpdate(Stream& packet, std::uint32_t& actorId, PendingActorUpdate& update, SmallVectorImpl<LightEmitter>& lights)
	{
		update = {};
		actorId = packet.ReadVariableUint32();
		update.Flags = packet.ReadValue<std::uint8_t>();
		if DEATH_UNLIKELY(actorId == 0 && update.Flags == 0) {
			// The end of the data, every player has the position in its flags
			return false;
		}

		update.HasPosition = (update.Flags & 0x01) != 0;
		if (update.HasPosition) {
			update.Pos.X = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
			update.Pos.Y = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
		}

		update.HasAnimation = (update.Flags & 0x02) != 0;
		if (update.HasAnimation) {
			auto& animation = update.Animation;
			animation.State = (AnimState)packet.ReadVariableUint32();
			animation.Rotation = packet.ReadValueAsLE<std::uint16_t>() * fRadAngle360 / UINT16_MAX;
			animation.ScaleX = (float)Half{packet.ReadValueAsLE<std::uint16_t>()};
			animation.ScaleY = (float)Half{packet.ReadValueAsLE<std::uint16_t>()};
			animation.RendererType = (Actors::ActorRendererType)packet.ReadValue<std::uint8_t>();
			animation.Alpha = packet.ReadValue<std::uint8_t>() / 255.0f;
			animation.Starts = packet.ReadValue<std::uint8_t>();
			std::uint32_t durationAndTransition = packet.ReadVariableUint32();
			animation.DurationMs = std::min<std::uint32_t>(durationAndTransition >> 1, Actors::Multiplayer::RemotedAnimation::MaxDurationMs);
			animation.IsTransition = (durationAndTransition & 1) != 0;
			animation.Frame = packet.ReadVariableUint32();
		}

		lights.clear();
		return ((update.Flags & 0x80) == 0 || DecodeRemotedLights(packet, lights, update.HasLightSwarm));
	}

	bool MpLevelHandler::HandleServerPacketUpdateAllActors(const Peer& peer, ArrayView<const std::uint8_t> data, std::int64_t sentTime, bool isDelayed)
	{
		MemoryStream packetCompressed(data);
		DeflateStream packet(packetCompressed);
		std::uint32_t now = packet.ReadVariableUint32();
		float elapsedFrames = (float)std::min<std::uint64_t>(packet.ReadVariableUint64(), MaxElapsedFrames);
		std::int64_t serverTime = (std::int64_t)packet.ReadVariableUint64();
		std::uint32_t actorCount = packet.ReadVariableUint32();

		bool forceResyncInvoked = (actorCount & 1) == 1;
		if DEATH_UNLIKELY(!forceResyncInvoked && _lastUpdated >= now) {
			return true;
		}

		bool forceResyncRequired = (!forceResyncInvoked && _lastUpdated + 1 < now);
		if (forceResyncRequired) {
			LOGD("[MP] ServerPacketType::UpdateAllActors - Force re-sync required ({} -> {})", _lastUpdated, now);
		} else if (forceResyncInvoked) {
			LOGD("[MP] ServerPacketType::UpdateAllActors - Force re-sync invoked ({} -> {})", _lastUpdated, now);
		}

		std::unique_lock lock(_lock);

		// Slowly, unless this client joined a level that runs for a while already. A round trip ahead, so it's as it will be
		// on the server once the position of the player gets there.
		constexpr float MaxTimeDifference = 2.0f * FrameTimer::FramesPerSecond;
		float currentFrames = elapsedFrames + _networkManager->GetRoundTripTimeMs() * FrameTimer::FramesPerSecond * 0.001f;
		_lastUpdated = now;
		_elapsedFrames = (std::abs(currentFrames - _elapsedFrames) > MaxTimeDifference ? currentFrames : lerp(_elapsedFrames, currentFrames, 0.05f));

		actorCount = std::min(actorCount >> 1, MaxUpdatedActorCount);

		SmallVector<LightEmitter, MaxRemotedLights> lights;
		// Nothing can be handed to the actors from here - this runs on the network thread, while the main thread
		// updates and draws them. A renderer type change even switches the shader, rebuilding the uniforms that are
		// being drawn, and the renderer walks the light list of an actor. It's all collected and applied there instead,
		// the lights in one flat block, the same way a newly created remote actor gets them.
		struct LightRange {
			std::uint32_t ActorID;
			std::uint32_t Count;
			bool HasSwarm;
		};
		SmallVector<LightRange, 16> pendingLightRanges;
		SmallVector<LightEmitter, MaxRemotedLights> pendingLights;
		SmallVector<std::pair<std::uint32_t, PendingActorUpdate>, 16> pendingUpdates;
		// The interpolation goes by when the update was sent, not by when it came or when a frame got to it
		if (isDelayed) {
			// The rest of the level is shown later too, so it belongs to where the players are
			sentTime += StateInterpolationBuffer::ServerDelay;
		} else {
			sentTime = _serverClock.ToLocal(serverTime, StateInterpolationBuffer::Now());
		}

		for (std::uint32_t i = 0; i < actorCount; i++) {
			std::uint32_t actorId;
			PendingActorUpdate update;
			if DEATH_UNLIKELY(!ReadActorUpdate(packet, actorId, update, lights)) {
				// Every remaining actor in the packet would be misread - drop the rest of it and let the next update recover
				LOGW("[MP] ServerPacketType::UpdateAllActors - Malformed packet");
				break;
			}
			update.Update = now;
			update.SentTime = sentTime;

			auto it = _remoteActors.find(actorId);
			if (it != _remoteActors.end()) {
				if (runtime_cast<Actors::Multiplayer::RemoteActor>(it->second.get()) != nullptr) {
					pendingUpdates.emplace_back(actorId, update);
					if ((update.Flags & 0x80) != 0) {
						pendingLightRanges.push_back({ actorId, (std::uint32_t)lights.size(), update.HasLightSwarm });
						pendingLights.append(lights.begin(), lights.end());
					}
				}
			} else {
				// The actor is made on the main thread (see HandleServerPacketCreateRemoteActor()), an update that comes first
				// is applied then - an actor that doesn't change again (a crate the server put on the ground) would keep what
				// it was made with otherwise
				constexpr std::size_t MaxPendingUpdates = 1024;
				auto pendingIt = _pendingActorUpdates.find(actorId);
				if (pendingIt == _pendingActorUpdates.end() && _pendingActorUpdates.size() < MaxPendingUpdates) {
					pendingIt = _pendingActorUpdates.try_emplace(actorId, PendingActorUpdate{}).first;
				}
				if (pendingIt != _pendingActorUpdates.end()) {
					// What isn't in this one is kept from those before
					PendingActorUpdate previous = Death::move(pendingIt->second);
					pendingIt->second = update;
					if ((update.Flags & 0x80) != 0) {
						pendingIt->second.Lights.assign(lights.begin(), lights.end());
					} else if ((previous.Flags & 0x80) != 0) {
						pendingIt->second.Flags |= 0x80;
						pendingIt->second.HasLightSwarm = previous.HasLightSwarm;
						pendingIt->second.Lights = Death::move(previous.Lights);
					}
					if (!update.HasPosition && previous.HasPosition) {
						pendingIt->second.HasPosition = true;
						pendingIt->second.Pos = previous.Pos;
						pendingIt->second.SentTime = previous.SentTime;
					}
					if (!update.HasAnimation && previous.HasAnimation) {
						pendingIt->second.HasAnimation = true;
						pendingIt->second.Animation = previous.Animation;
					}
				}
			}
		}

		// Released unconditionally, before anything below can send. Unlocking only on the branch that had
		// lights to queue made it depend on the contents of a packet whether the SendTo() further down runs
		// with the lock held, so any lock ordering inside the network manager was exercised both ways.
		lock.unlock();

		if (!pendingUpdates.empty()) {
			InvokeAsync([this, pendingUpdates = Death::move(pendingUpdates), sentTime, isDelayed]() {
				std::unique_lock lock(_lock);
				for (const auto& [actorId, pending] : pendingUpdates) {
					auto it = _remoteActors.find(actorId);
					if (it != _remoteActors.end()) {
						if (auto* remoteActor = runtime_cast<Actors::Multiplayer::RemoteActor>(it->second.get())) {
							// Positions of players were taken already by TakeSpectatedPositions()
							bool isPositionTaken = (isDelayed && _playerNames.contains(actorId));
							if (pending.HasPosition && !isPositionTaken) {
								remoteActor->SyncPositionWithServer(pending.Pos, sentTime);
							}
							if (pending.HasAnimation) {
								remoteActor->SyncAnimationWithServer(pending.Animation, (pending.Flags & 0x08) != 0);
							}
							remoteActor->SyncMiscWithServer(isPositionTaken ? pending.Flags & ~0x40 : pending.Flags);
						}
					}
				}
			});
		}

		if (!pendingLightRanges.empty()) {
			InvokeAsync([this, pendingLightRanges = Death::move(pendingLightRanges), pendingLights = Death::move(pendingLights)]() {
				std::unique_lock lock(_lock);

				std::uint32_t offset = 0;
				for (const LightRange& range : pendingLightRanges) {
					auto it = _remoteActors.find(range.ActorID);
					if (it != _remoteActors.end()) {
						if (auto* remoteActor = runtime_cast<Actors::Multiplayer::RemoteActor>(it->second.get())) {
							remoteActor->SyncLightsWithServer(arrayView(pendingLights.data() + offset, range.Count), range.HasSwarm);
						}
					}
					offset += range.Count;
				}
			});
		}

		if (forceResyncRequired) {
			_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::ForceResyncActors, {});
		}
		return true;
	}

	bool MpLevelHandler::HandleServerPacketChangeRemoteActorMetadata(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t actorId = packet.ReadVariableUint32();
		// TODO: Flags are unused
		DEATH_UNUSED std::uint8_t flags = packet.ReadValue<std::uint8_t>();
		std::uint32_t metadataLength = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(metadataLength > 512) {
			// Refuse an implausibly long (attacker-controlled) length before allocating a buffer for it
			LOGW("[MP] ServerPacketType::ChangeRemoteActorMetadata - Malformed packet");
			return true;
		}
		String metadataPath = ReadString(packet, metadataLength);

		if DEATH_UNLIKELY(!metadataPath.empty() && !Formats::LevelFile::IsSafeTileSetPath(metadataPath)) {
			LOGW("[MP] ServerPacketType::ChangeRemoteActorMetadata - Malformed packet");
			return true;
		}

		LOGD("[MP] ServerPacketType::ChangeRemoteActorMetadata - id: {}, metadata: \"{}\"", actorId, metadataPath);

		InvokeAsync([this, actorId, metadataPath = Death::move(metadataPath)]() mutable {
			std::unique_lock lock(_lock);
			auto it = _remoteActors.find(actorId);
			if DEATH_LIKELY(it != _remoteActors.end()) {
				if (auto* remoteActor = runtime_cast<Actors::Multiplayer::RemoteActor>(it->second.get())) {
					remoteActor->ChangeMetadata(metadataPath);
				}
			}
		});
		return true;
		return false;
	}

	bool MpLevelHandler::HandleServerPacketMarkRemoteActorAsPlayer(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t actorId = packet.ReadVariableUint32();
		std::uint8_t flags = packet.ReadValue<std::uint8_t>();
		std::uint32_t playerNameLength = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(playerNameLength > 256) {
			// Refuse an implausibly long (attacker-controlled) length before allocating a buffer for it
			LOGW("[MP] ServerPacketType::MarkRemoteActorAsPlayer - Malformed packet");
			return true;
		}
		String playerName = ReadString(packet, playerNameLength);

		// Per-player recolor is only present when the HasFurColor flag is set (the idle-state broadcast
		// reuses this packet type with no color); the team and the number of the client are present when the HasTeam flag is set
		bool hasFurColor = (flags & 0x02) != 0;
		std::uint32_t furColor = (hasFurColor ? packet.ReadValueAsLE<std::uint32_t>() : 0);
		bool hasTeam = (flags & 0x04) != 0;
		std::uint8_t team = (hasTeam ? packet.ReadValue<std::uint8_t>() : 0);
		std::uint32_t clientID = (hasTeam ? packet.ReadVariableUint32() : 0);

		LOGD("[MP] ServerPacketType::MarkRemoteActorAsPlayer - actorId: {}, flags: 0x{:.2x}, name: \"{}\"", actorId, flags, playerName);

		InvokeAsync([this, actorId, flags, hasFurColor, furColor, hasTeam, team, clientID, playerName = Death::move(playerName)]() mutable {
			if (actorId == _lastSpawnedActorId) {
				if (!playerName.empty()) {
					// Player name is optional, so only set it if it's not empty
					if (auto peerDesc = _networkManager->GetPeerDescriptor(LocalPeer)) {
						peerDesc->PlayerName = Death::move(playerName);
					}
				}
				if (hasTeam) {
					if (auto peerDesc = _networkManager->GetPeerDescriptor(LocalPeer)) {
						peerDesc->Team = team;
					}
				}
			} else {
				auto it = _playerNames.try_emplace(actorId, PlayerName{});
#if defined(WITH_ANGELSCRIPT)
				if (hasTeam && _scripts != nullptr) {
					// Its actor was made again or it's another player, the server tells the mode after this one
					_scripts->SetRemotePlayerSpriteMode(actorId, -1);
				}
#endif
				if (!playerName.empty()) {
					// Player name is optional, so only set it if it's not empty
					it.first->second.Name = Death::move(playerName);
				}
				it.first->second.Flags = flags;
				if (hasTeam) {
					it.first->second.Team = team;
					it.first->second.ClientID = clientID;
				}
				if (hasFurColor) {
					it.first->second.FurColor = furColor;
				}

				if (hasFurColor || hasTeam) {
					// (Re)apply the effective color if the actor already exists (otherwise CreateRemoteActor
					// picks it up from _playerNames). Team coloring can force a color even when the player
					// has none of their own, so this runs whenever the color or team is known.
					RecolorRemoteActor(actorId, it.first->second.FurColor, it.first->second.Team, it.first->second.ModeFlags);
				}
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketUpdatePositionsInRound(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t count = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(count > 1024) {
			// Refuse an implausible (attacker-controlled) count before allocating a buffer for it
			LOGW("[MP] ServerPacketType::UpdatePositionsInRound - Malformed packet");
			return true;
		}
		SmallVector<PlayerPositionInRound, 0> positions;
		positions.resize_for_overwrite(count);
		for (std::uint32_t i = 0; i < count; i++) {
			std::uint32_t playerIdx = packet.ReadVariableUint32();
			std::uint32_t positionInRound = packet.ReadVariableUint32();
			std::uint32_t pointsInRound = packet.ReadVariableUint32();
			positions[i] = { playerIdx, positionInRound, pointsInRound };
		}
		// Applied on the main thread, because the HUD iterates the list there
		InvokeAsync([this, positions = Death::move(positions)]() mutable {
			_positionsInRound = Death::move(positions);
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketSyncMinimapTrack(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		Vector2i boundsMin, boundsMax;
		boundsMin.X = packet.ReadVariableInt32();
		boundsMin.Y = packet.ReadVariableInt32();
		boundsMax.X = packet.ReadVariableInt32();
		boundsMax.Y = packet.ReadVariableInt32();
		std::uint32_t count = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(count > 8192) {
			// Refuse an implausible (attacker-controlled) count before allocating a buffer for it
			LOGW("[MP] ServerPacketType::SyncMinimapTrack - Malformed packet");
			return true;
		}
		SmallVector<RaceCheckpoint, 0> checkpoints;
		checkpoints.resize_for_overwrite(count);
		for (std::uint32_t i = 0; i < count; i++) {
			std::int32_t x = packet.ReadVariableInt32();
			std::int32_t y = packet.ReadVariableInt32();
			std::uint16_t order = (std::uint16_t)packet.ReadVariableUint32();
			std::uint8_t group = packet.ReadValue<std::uint8_t>();
			checkpoints[i] = { Vector2i(x, y), order, group };
		}
		std::uint32_t markerCount = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(markerCount > 1024) {
			LOGW("[MP] ServerPacketType::SyncMinimapTrack - Malformed packet");
			return true;
		}
		SmallVector<Vector2i, 0> markers;
		markers.resize_for_overwrite(markerCount);
		for (std::uint32_t i = 0; i < markerCount; i++) {
			std::int32_t x = packet.ReadVariableInt32();
			std::int32_t y = packet.ReadVariableInt32();
			markers[i] = Vector2i(x, y);
		}
		// Applied on the main thread, because the minimap iterates these lists there
		InvokeAsync([this, boundsMin, boundsMax, checkpoints = Death::move(checkpoints), markers = Death::move(markers)]() mutable {
			_minimapBoundsMin = boundsMin;
			_minimapBoundsMax = boundsMax;
			_orderedRaceCheckpoints = Death::move(checkpoints);
			_raceStartMarkers = Death::move(markers);
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketSyncTeamScores(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint8_t teamCount = packet.ReadValue<std::uint8_t>();
		if DEATH_UNLIKELY(teamCount > MaxTeamCount) {
			// Each one can have a flag and a base
			LOGW("[MP] ServerPacketType::SyncTeamScores - Malformed packet");
			return true;
		}
		SmallVector<std::uint32_t, 0> teamScores;
		teamScores.resize_for_overwrite(teamCount);
		for (std::uint8_t i = 0; i < teamCount; i++) {
			teamScores[i] = packet.ReadVariableUint32();
		}
		bool isCtf = (packet.ReadValue<std::uint8_t>() != 0);
		SmallVector<CtfClientFlag, 0> flags;
		if (isCtf) {
			flags.resize(teamCount);
			for (std::uint8_t i = 0; i < teamCount; i++) {
				flags[i].State = packet.ReadValue<std::uint8_t>();
				flags[i].BasePos.X = (float)packet.ReadVariableInt32();
				flags[i].BasePos.Y = (float)packet.ReadVariableInt32();
				flags[i].CarrierActorId = packet.ReadVariableUint32();
			}
		}
		SmallVector<std::int32_t, 0> teamExtras;
		teamExtras.resize_for_overwrite(teamCount);
		for (std::uint8_t i = 0; i < teamCount; i++) {
			teamExtras[i] = packet.ReadVariableInt32();
		}
		// Applied on the main thread - UpdateCtfClient() iterates _ctfFlagStates and owns the visual actors there
		InvokeAsync([this, isCtf, teamScores = Death::move(teamScores), teamExtras = Death::move(teamExtras), flags = Death::move(flags)]() mutable {
			_teamScores = Death::move(teamScores);
			_teamExtras = Death::move(teamExtras);
			if (isCtf) {
				// Update state/positions in place, preserving the client-local visual actor pointers
				if (_ctfFlagStates.size() != flags.size()) {
					// Team count changed - drop any stale local actors and resize
					for (auto& info : _ctfFlagStates) {
						if (info.FlagActor != nullptr) info.FlagActor->SetState(Actors::ActorState::IsDestroyed, true);
						if (info.BaseActor != nullptr) info.BaseActor->SetState(Actors::ActorState::IsDestroyed, true);
					}
					_ctfFlagStates.clear();
					_ctfFlagStates.resize(flags.size());
				}
				for (std::size_t i = 0; i < flags.size(); i++) {
					_ctfFlagStates[i].State = flags[i].State;
					_ctfFlagStates[i].BasePos = flags[i].BasePos;
					_ctfFlagStates[i].CarrierActorId = flags[i].CarrierActorId;
				}
			} else {
				for (auto& info : _ctfFlagStates) {
					if (info.FlagActor != nullptr) info.FlagActor->SetState(Actors::ActorState::IsDestroyed, true);
					if (info.BaseActor != nullptr) info.BaseActor->SetState(Actors::ActorState::IsDestroyed, true);
				}
				_ctfFlagStates.clear();
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketSyncGameModeObjects(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t count = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(count > 1024) {
			LOGW("[MP] ServerPacketType::SyncGameModeObjects - Malformed packet");
			return true;
		}

		SmallVector<GameModeObject, 0> objects;
		objects.reserve(count);
		for (std::uint32_t i = 0; i < count; i++) {
			GameModeObject& obj = objects.emplace_back();
			obj.Id = packet.ReadVariableUint32();
			obj.Type = (GameModeObjectType)packet.ReadValue<std::uint8_t>();
			obj.Team = packet.ReadValue<std::uint8_t>();
			obj.CapturingTeam = packet.ReadValue<std::uint8_t>();
			obj.Progress = packet.ReadValue<std::uint8_t>();
			obj.Direction = packet.ReadValue<std::int8_t>();
			obj.Pos.X = (float)packet.ReadVariableInt32();
			obj.Pos.Y = (float)packet.ReadVariableInt32();
			obj.CarrierPlayerIndex = packet.ReadVariableUint32();
			std::uint8_t nameLength = packet.ReadValue<std::uint8_t>();
			obj.Name = String(NoInit, nameLength);
			if DEATH_UNLIKELY(packet.Read(obj.Name.data(), nameLength) != nameLength) {
				LOGW("[MP] ServerPacketType::SyncGameModeObjects - Malformed packet");
				return true;
			}
		}

		// Applied on the main thread, UpdateGameModeObjectVisuals() owns the actors there
		InvokeAsync([this, objects = Death::move(objects)]() mutable {
			_gameModeObjects = Death::move(objects);
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketSyncScoreboard(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t count = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(count > 1024) {
			// Refuse an implausible (attacker-controlled) count before allocating a buffer for it
			LOGW("[MP] ServerPacketType::SyncScoreboard - Malformed packet");
			return true;
		}
		SmallVector<PlayerScore, 0> scoreboard;
		SmallVector<std::uint32_t, 0> actorIds;
		scoreboard.reserve(count);
		actorIds.reserve(count);
		for (std::uint32_t i = 0; i < count; i++) {
			std::uint32_t actorId = packet.ReadVariableUint32();
			PlayerScore score;
			score.Team = packet.ReadValue<std::uint8_t>();
			score.Kills = packet.ReadVariableUint32();
			score.Deaths = packet.ReadVariableUint32();
			score.Points = packet.ReadVariableUint32();
			score.Extra = packet.ReadVariableUint32();
			score.PingMs = packet.ReadVariableInt32();
			std::uint32_t nameLength = packet.ReadVariableUint32();
			if DEATH_UNLIKELY(nameLength > 1024) {
				LOGW("[MP] ServerPacketType::SyncScoreboard - Malformed packet");
				return true;
			}
			score.Name = ReadString(packet, nameLength);
			score.IsLocal = false;
			actorIds.push_back(actorId);
			scoreboard.push_back(Death::move(score));
		}

		// IsLocal, sorting and the swap happen on the main thread (_lastSpawnedActorId and _scoreboard are owned there)
		InvokeAsync([this, scoreboard = Death::move(scoreboard), actorIds = Death::move(actorIds)]() mutable {
			for (std::size_t i = 0; i < scoreboard.size(); i++) {
				scoreboard[i].IsLocal = (actorIds[i] == _lastSpawnedActorId);
				auto it = _playerNames.find(actorIds[i]);
				if (it != _playerNames.end()) {
					it->second.Kills = scoreboard[i].Kills;
					it->second.Deaths = scoreboard[i].Deaths;
				}
			}
			nCine::sort(scoreboard.begin(), scoreboard.end(), [](const PlayerScore& a, const PlayerScore& b) {
				return (a.Points != b.Points ? a.Points > b.Points : a.Kills > b.Kills);
			});
			_scoreboard = Death::move(scoreboard);
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketSyncRoundResults(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t count = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(count > MaxRoundResults) {
			// Refuse an implausible (attacker-controlled) count before allocating a buffer for it
			LOGW("[MP] ServerPacketType::SyncRoundResults - Malformed packet");
			return true;
		}

		SmallVector<RoundResult, 0> results;
		results.reserve(count);
		for (std::uint32_t i = 0; i < count; i++) {
			RoundResult result;
			result.ActorID = packet.ReadVariableUint32();
			result.Position = packet.ReadVariableUint32();
			result.Score = packet.ReadVariableUint32();
			result.Extra = packet.ReadVariableUint32();
			result.TimeSecs = packet.ReadVariableUint32() * 0.001f;
			result.Finished = (packet.ReadValue<std::uint8_t>() != 0);
			result.Team = packet.ReadValue<std::uint8_t>();
			std::uint32_t nameLength = packet.ReadVariableUint32();
			if DEATH_UNLIKELY(nameLength > 1024) {
				LOGW("[MP] ServerPacketType::SyncRoundResults - Malformed packet");
				return true;
			}
			result.Name = ReadString(packet, nameLength);
			result.IsLocal = false;
			results.push_back(Death::move(result));
		}

		// IsLocal and the swap happen on the main thread (_lastSpawnedActorId and _roundResults are owned there)
		InvokeAsync([this, results = Death::move(results)]() mutable {
			for (auto& result : results) {
				result.IsLocal = (result.ActorID == _lastSpawnedActorId);
			}
			_roundResults = Death::move(results);
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPlayerSetProperty(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		PlayerPropertyType propertyType = (PlayerPropertyType)packet.ReadValue<std::uint8_t>();
		std::uint32_t playerIndex = packet.ReadVariableUint32();

		// The role in the game mode is tracked for every player, it's shown next to their name and may force a color
		if (propertyType == PlayerPropertyType::ModeState) {
			std::uint8_t modeFlags = packet.ReadValue<std::uint8_t>();
			std::uint32_t modePoints = packet.ReadVariableUint32();
			std::uint32_t modeCarried = packet.ReadVariableUint32();
			std::int32_t modeLives = packet.ReadVariableInt32();
			InvokeAsync([this, playerIndex, modeFlags, modePoints, modeCarried, modeLives]() {
				if (playerIndex == _lastSpawnedActorId) {
					if (auto peerDesc = _networkManager->GetPeerDescriptor(LocalPeer)) {
						bool flagsChanged = (peerDesc->ModeFlags != modeFlags);
						peerDesc->ModeFlags = modeFlags;
						peerDesc->ModePoints = modePoints;
						peerDesc->ModeCarried = modeCarried;
						peerDesc->ModeLives = modeLives;
						if (flagsChanged && !_players.empty()) {
							_players[0]->RefreshColorPalette();
						}
					}
				} else {
					auto it = _playerNames.try_emplace(playerIndex, PlayerName{});
					it.first->second.ModeLives = modeLives;
					if (it.first->second.ModeFlags != modeFlags) {
						it.first->second.ModeFlags = modeFlags;
						RecolorRemoteActor(playerIndex, it.first->second.FurColor, it.first->second.Team, modeFlags);
					}
				}
			});
			return true;
		}

		// Team is tracked for every player (not just the local one) so the HUD/nametags can color them
		if (propertyType == PlayerPropertyType::Team) {
			std::uint8_t team = packet.ReadValue<std::uint8_t>();
			InvokeAsync([this, playerIndex, team]() {
				if (playerIndex == _lastSpawnedActorId) {
					if (auto peerDesc = _networkManager->GetPeerDescriptor(LocalPeer)) {
						peerDesc->Team = team;
					}
					// Recolor the local player: with team coloring on, GetEffectiveFurColor now resolves
					// the new team (no-op otherwise)
					if (!_players.empty()) {
						_players[0]->RefreshColorPalette();
					}
				} else {
					auto it = _playerNames.try_emplace(playerIndex, PlayerName{});
					it.first->second.Team = team;
					// Recolor the matching remote actor for its new team
					RecolorRemoteActor(playerIndex, it.first->second.FurColor, team, it.first->second.ModeFlags);
				}
			});
			return true;
		}

		// Spectate state is tracked for every player (not just the local one), because spectators are left out
		// of the minimap and of the follow cycle another spectator steps through
		if (propertyType == PlayerPropertyType::Spectate) {
			SpectateMode spectateMode = (SpectateMode)packet.ReadValue<std::uint8_t>();

			LOGD("[MP] ServerPacketType::PlayerSetProperty::Spectate - playerIndex: {}, mode: 0x{:.2x}", playerIndex, spectateMode);

			InvokeAsync([this, playerIndex, spectateMode]() {
				if (playerIndex == _lastSpawnedActorId) {
					if (!_players.empty()) {
						auto* player = static_cast<RemotablePlayer*>(_players[0]);
						player->GetPeerDescriptor()->IsSpectating = spectateMode;
					}
					if ((spectateMode & SpectateMode::Mask) == SpectateMode::None) {
						// Not spectating anymore, so drop whoever was being followed
						StopSpectateFollow();
					}
				} else {
					auto it = _playerNames.try_emplace(playerIndex, PlayerName{});
					it.first->second.IsSpectating = ((spectateMode & SpectateMode::Mask) != SpectateMode::None);
				}
			});
			return true;
		}

		// The script runs only on the machine of its player, the others are told how it draws the player
		if (propertyType == PlayerPropertyType::SpriteMode) {
			std::int32_t spriteMode = packet.ReadVariableInt32();
			InvokeAsync([this, playerIndex, spriteMode]() {
#if defined(WITH_ANGELSCRIPT)
				if (_scripts != nullptr && playerIndex != _lastSpawnedActorId) {
					_scripts->SetRemotePlayerSpriteMode(playerIndex, spriteMode);
				}
#endif
			});
			return true;
		}

		// Shield drives a visible decoration for every player, so it is applied to the local player or
		// to the matching RemoteActor; the server broadcasts it to all peers, not just the owner.
		if (propertyType == PlayerPropertyType::Shield) {
			ShieldType shieldType = (ShieldType)packet.ReadValue<std::uint8_t>();
			std::int32_t timeLeft = packet.ReadVariableInt32();

			LOGD("[MP] ServerPacketType::PlayerSetProperty::Shield - playerIndex: {}, shieldType: {}, timeLeft: {}", playerIndex, shieldType, timeLeft);

			InvokeAsync([this, playerIndex, shieldType, timeLeft]() {
				if (playerIndex == _lastSpawnedActorId) {
					if (!_players.empty()) {
						_players[0]->SetShield(shieldType, float(timeLeft));
					}
				} else {
					std::unique_lock lock(_lock);
					auto it = _remoteActors.find(playerIndex);
					if (it != _remoteActors.end()) {
						if (auto* remoteActor = runtime_cast<Actors::Multiplayer::RemoteActor>(it->second.get())) {
							remoteActor->SetShield(shieldType, float(timeLeft));
						}
					}
				}
			});
			return true;
		}

		if (propertyType == PlayerPropertyType::SugarRush) {
			std::int32_t timeLeft = packet.ReadVariableInt32();

			LOGD("[MP] ServerPacketType::PlayerSetProperty::SugarRush - playerIndex: {}, timeLeft: {}", playerIndex, timeLeft);

			InvokeAsync([this, playerIndex, timeLeft]() {
				if (playerIndex == _lastSpawnedActorId) {
					// Food is collected server-side, so this is the only way the client learns its own player entered
					// sugar rush - applying it locally turns the player white, plays the music, spawns the star trail
					// and makes the local prediction agree with the server. A zero time ends it, which can happen
					// before the local timer would have run out (e.g. when the server activates a boss).
					if (!_players.empty()) {
						if (timeLeft > 0) {
							_players[0]->ActivateSugarRush((float)timeLeft);
						} else {
							_players[0]->DeactivateSugarRush();
						}
					}
				} else {
					// Another player turns white through the actor updates, but its star trail is spawned here
					std::unique_lock lock(_lock);
					auto it = _remoteActors.find(playerIndex);
					if (it != _remoteActors.end()) {
						if (auto* remoteActor = runtime_cast<Actors::Multiplayer::RemoteActor>(it->second.get())) {
							remoteActor->SetSugarRush((float)timeLeft);
						}
					}
				}
			});
			return true;
		}

		// The local player simulates the modifier, the other players only show its decoration - the lizard copter is
		// a separate remote actor, which the server destroys as soon as it's mounted, so it's kept alive by the rider
		if (propertyType == PlayerPropertyType::Modifier) {
			Actors::Player::Modifier modifier = (Actors::Player::Modifier)packet.ReadValue<std::uint8_t>();
			std::uint32_t decorActorId = packet.ReadVariableUint32();
			float copterFramesLeft = (float)packet.ReadVariableUint32();

			LOGD("[MP] ServerPacketType::PlayerSetProperty::Modifier - playerIndex: {}, modifier: {}, decor: {}", playerIndex, modifier, decorActorId);

			InvokeAsync([this, playerIndex, modifier, decorActorId, copterFramesLeft]() {
				std::unique_lock lock(_lock);
				std::shared_ptr<Actors::ActorBase> decor;
				if (modifier == Actors::Player::Modifier::LizardCopter) {
					auto it = _remoteActors.find(decorActorId);
					if (it != _remoteActors.end()) {
						decor = it->second;
					}
				}

				if (playerIndex == _lastSpawnedActorId) {
					// Player::SetModifier() only detaches the decoration, which lets a remote actor keep interpolating
					// its own (no longer updated) position against the rider's
					if (!_players.empty() && _players[0]->SetModifier(modifier, decor)) {
						if (decor != nullptr) {
							decor->OnAttach(_players[0]);
						}
						if (modifier == Actors::Player::Modifier::LizardCopter) {
							_players[0]->SetCopterFlight(copterFramesLeft);
						}
					}
				} else {
					auto it = _remoteActors.find(playerIndex);
					if (it != _remoteActors.end()) {
						if (auto* remoteActor = runtime_cast<Actors::Multiplayer::RemoteActor>(it->second.get())) {
							remoteActor->SetModifierDecor(Death::move(decor));
						}
					}
				}
			});
			return true;
		}

		if DEATH_UNLIKELY(_lastSpawnedActorId != playerIndex) {
			LOGD("[MP] ServerPacketType::PlayerSetProperty - Received playerIndex {} instead of {}", playerIndex, _lastSpawnedActorId);
			return true;
		}

		switch (propertyType) {
			case PlayerPropertyType::AmbientLight: {
				std::uint8_t flags = packet.ReadValue<std::uint8_t>();
				float value = packet.ReadValueAsLE<float>();

				LOGD("[MP] ServerPacketType::PlayerSetProperty::AmbientLight - flags: 0x{:.2x}, value: {}", flags, value);

				InvokeAsync([this, flags, value]() {
					if (!_players.empty()) {
						if ((flags & 0x02) != 0) {
							// Checkpoints are activated server-side, so this is the only way the client learns what to
							// go back to when it dies, everything collected until then is known here already
							_players[0]->SetCheckpoint(_players[0]->_pos, value);
						}
						if ((flags & 0x01) != 0) {
							LevelHandler::SetAmbientLight(_players[0], value);
						}
					}
				});
				break;
			}
			case PlayerPropertyType::PlayerType: {
				PlayerType type = (PlayerType)packet.ReadValue<std::uint8_t>();
				InvokeAsync([this, type]() {
					if (!_players.empty()) {
						_players[0]->MorphTo(type);
					}
				});
				break;
			}
			case PlayerPropertyType::Lives: {
				std::int32_t lives = packet.ReadVariableInt32();
				InvokeAsync([this, lives]() {
					if (!_players.empty()) {
						_players[0]->_lives = lives;
					}
				});
				break;
			}
			case PlayerPropertyType::Health: {
				std::int32_t health = packet.ReadVariableInt32();
				InvokeAsync([this, health]() {
					if (!_players.empty()) {
						_players[0]->SetHealth(health);
					}
				});
				break;
			}
			case PlayerPropertyType::Controllable: {
				std::uint8_t enable = packet.ReadValue<std::uint8_t>();
				InvokeAsync([this, enable]() {
					if (!_players.empty()) {
						_players[0]->_controllableExternal = (enable != 0);
					}
				});
				break;
			}
			case PlayerPropertyType::Invulnerable: {
				std::int32_t timeLeft = packet.ReadVariableInt32();
				Actors::Player::InvulnerableType type = (Actors::Player::InvulnerableType)packet.ReadValue<std::uint8_t>();
				InvokeAsync([this, timeLeft, type]() {
					if (!_players.empty()) {
						_players[0]->SetInvulnerability(float(timeLeft), type);
					}
				});
				break;
			}
			case PlayerPropertyType::FlyCheat: {
				bool active = (packet.ReadValue<std::uint8_t>() != 0);

				LOGD("[MP] ServerPacketType::PlayerSetProperty::FlyCheat - active: {}", active);

				// Cheats are applied on the server, but the client simulates its own movement, so it has to know
				// about unlimited copter flight as well. Always arrives before the matching Modifier property,
				// which is where the flight duration is actually decided.
				InvokeAsync([this, active]() {
					if (!_players.empty()) {
						_players[0]->EnableFlyCheat(active);
					}
				});
				break;
			}
			case PlayerPropertyType::GravityFlipped: {
				bool flipped = (packet.ReadValue<std::uint8_t>() != 0);

				LOGD("[MP] ServerPacketType::PlayerSetProperty::GravityFlipped - flipped: {}", flipped);

				InvokeAsync([this, flipped]() {
					if (!_players.empty()) {
						_players[0]->SetGravityFlipped(flipped);
					}
				});
				break;
			}
			case PlayerPropertyType::Dizzy: {
				std::int32_t timeLeft = packet.ReadVariableInt32();
				InvokeAsync([this, timeLeft]() {
					if (!_players.empty()) {
						_players[0]->SetDizzy(float(timeLeft));
					}
				});
				break;
			}
			case PlayerPropertyType::BeingStoodOn: {
				bool beingStoodOn = (packet.ReadValue<std::uint8_t>() != 0);
				InvokeAsync([this, beingStoodOn]() {
					if (!_players.empty()) {
						// Our own player is predicted locally, so it can't detect a remote player standing on
						// it - the server tells us, and PushSolidObjects leaves this flag alone on a client
						_players[0]->_beingStoodOn = beingStoodOn;
					}
				});
				break;
			}
			case PlayerPropertyType::Freeze: {
				std::int32_t timeLeft = packet.ReadVariableInt32();
				InvokeAsync([this, timeLeft]() {
					if (!_players.empty()) {
						_players[0]->Freeze(float(timeLeft));
					}
				});
				break;
			}
			case PlayerPropertyType::HeldAt: {
				float posX = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
				float posY = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
				std::int32_t timeLeft = packet.ReadVariableInt32();
				InvokeAsync([this, posX, posY, timeLeft]() {
					if (!_players.empty() && timeLeft > 0) {
						// The server has already decided, so it's applied whatever the player is doing here
						_players[0]->_controllable = true;
						_players[0]->HoldAt(Vector2f(posX, posY), float(timeLeft));
					}
				});
				break;
			}
			case PlayerPropertyType::LimitCameraView: {
				std::int32_t left = packet.ReadVariableInt32();
				std::int32_t width = packet.ReadVariableInt32();
				std::int32_t playerPosX = packet.ReadVariableInt32();
				std::int32_t playerPosY = packet.ReadVariableInt32();

				LOGD("[MP] ServerPacketType::PlayerSetProperty::LimitCameraView - left: {}, width: {}, playerPos: [{}, {}]", left, width, playerPosX, playerPosY);

				InvokeAsync([this, left, width, playerPosX, playerPosY]() {
					// The server moves the players who are out of it
					LimitCameraView(!_players.empty() ? _players[0] : nullptr, Vector2f(playerPosX, playerPosY), left, width);
				});
				break;
			}
			case PlayerPropertyType::OverrideCameraView: {
				std::int32_t rawX = packet.ReadVariableInt32();
				std::int32_t rawY = packet.ReadVariableInt32();
				std::uint8_t flags = packet.ReadValue<std::uint8_t>();
				CameraOverride modeX, modeY;
				bool instant;
				if ((flags & OverrideCameraViewModes) != 0) {
					modeX = CameraOverride((flags >> 1) & 0x03);
					modeY = CameraOverride((flags >> 3) & 0x03);
					instant = ((flags & 0x20) != 0);
				} else {
					// A server that sent only the position fixed the camera there, an axis it let go of came as the lowest number
					modeX = (rawX == INT32_MIN ? CameraOverride::Follow : CameraOverride::Fix);
					modeY = (rawY == INT32_MIN ? CameraOverride::Follow : CameraOverride::Fix);
					instant = true;
				}
				float x = rawX * 0.01f;
				float y = rawY * 0.01f;
				bool centered = ((flags & 0x01) == 0);

				LOGD("[MP] ServerPacketType::PlayerSetProperty::OverrideCameraView - x: {} ({}), y: {} ({}), centered: {}, instant: {}",
					x, std::int32_t(modeX), y, std::int32_t(modeY), centered, instant);

				InvokeAsync([this, modeX, x, modeY, y, centered, instant]() {
					if (!_players.empty()) {
						OverrideCameraView(_players[0], modeX, x, modeY, y, centered, instant);
					}
				});
				break;
			}
			case PlayerPropertyType::ShakeCameraView: {
				float duration = packet.ReadVariableInt32() * 0.01f;

				LOGD("[MP] ServerPacketType::PlayerSetProperty::ShakeCameraView - duration: {}", duration);

				InvokeAsync([this, duration]() {
					if (!_players.empty()) {
						ShakeCameraView(_players[0], duration);
					}
				});
				break;
			}
			case PlayerPropertyType::WeaponAmmo: {
				std::uint8_t weaponType = packet.ReadValue<std::uint8_t>();
				std::uint16_t weaponAmmo = packet.ReadValueAsLE<std::uint16_t>();
				InvokeAsync([this, weaponType, weaponAmmo]() {
					if (!_players.empty() && weaponType < arraySize(_players[0]->_inventory.WeaponAmmo)) {
						_players[0]->_inventory.WeaponAmmo[weaponType] = weaponAmmo;
					}
				});
				break;
			}
			case PlayerPropertyType::WeaponUpgrades: {
				std::uint8_t weaponType = packet.ReadValue<std::uint8_t>();
				std::uint8_t weaponUpgrades = packet.ReadValue<std::uint8_t>();
				InvokeAsync([this, weaponType, weaponUpgrades]() {
					if (!_players.empty() && weaponType < arraySize(_players[0]->_inventory.WeaponUpgrades)) {
						_players[0]->_inventory.WeaponUpgrades[weaponType] = weaponUpgrades;
					}
				});
				break;
			}
			case PlayerPropertyType::Coins: {
				std::int32_t newCount = packet.ReadVariableInt32();
				InvokeAsync([this, newCount]() {
					if (!_players.empty()) {
						_players[0]->_inventory.Coins = newCount;
						_hud->ShowCoins(newCount);
					}
				});
				break;
			}
			case PlayerPropertyType::Gems: {
				std::uint8_t gemType = packet.ReadValue<std::uint8_t>();
				std::int32_t newCount = packet.ReadVariableInt32();
				InvokeAsync([this, gemType, newCount]() {
					if (!_players.empty() && gemType < arraySize(_players[0]->_inventory.Gems)) {
						_players[0]->_inventory.Gems[gemType] = newCount;
						_hud->ShowGems(gemType, newCount);
					}
				});
				break;
			}
			case PlayerPropertyType::Score: {
				std::int32_t score = packet.ReadVariableInt32();
				InvokeAsync([this, score]() {
					if (!_players.empty()) {
						_players[0]->_score = score;
					}
				});
				break;
			}
			case PlayerPropertyType::Points: {
				std::uint32_t points = packet.ReadVariableUint32();
				std::uint32_t totalPoints = packet.ReadVariableUint32();

				InvokeAsync([this, points, totalPoints]() {
					if (!_players.empty()) {
						auto* player = static_cast<RemotablePlayer*>(_players[0]);
						player->GetPeerDescriptor()->Points = points;
					}

					auto& serverConfig = _networkManager->GetServerConfiguration();
					serverConfig.TotalPlayerPoints = totalPoints;
				});
				break;
			}
			case PlayerPropertyType::Deaths: {
				std::uint32_t deaths = packet.ReadVariableUint32();
				InvokeAsync([this, deaths]() {
					if (!_players.empty()) {
						auto* player = static_cast<RemotablePlayer*>(_players[0]);
						player->GetPeerDescriptor()->Deaths = deaths;
					}
				});
				break;
			}
			case PlayerPropertyType::Kills: {
				std::uint32_t kills = packet.ReadVariableUint32();
				InvokeAsync([this, kills]() {
					if (!_players.empty()) {
						auto* player = static_cast<RemotablePlayer*>(_players[0]);
						player->GetPeerDescriptor()->Kills = kills;
					}
				});
				break;
			}
			case PlayerPropertyType::Laps: {
				std::uint32_t currentLaps = packet.ReadVariableUint32();
				//std::uint32_t totalLaps = packet.ReadVariableUint32();
				InvokeAsync([this, currentLaps]() {
					if (!_players.empty()) {
						auto* player = static_cast<RemotablePlayer*>(_players[0]);
						auto peerDesc = player->GetPeerDescriptor();
						peerDesc->Laps = currentLaps;
						peerDesc->LapStarted = TimeStamp::Now();
					}
				});
				break;
			}
			case PlayerPropertyType::TreasureCollected: {
				std::uint32_t treasureCollected = packet.ReadVariableUint32();
				InvokeAsync([this, treasureCollected]() {
					if (!_players.empty()) {
						auto* player = static_cast<RemotablePlayer*>(_players[0]);
						player->GetPeerDescriptor()->TreasureCollected = treasureCollected;
					}
				});
				break;
			}
			default: {
				LOGD("[MP] ServerPacketType::PlayerSetProperty - Received unknown property {}", propertyType);
				break;
			}
		}
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPlayerResetProperties(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		if (_lastSpawnedActorId != playerIndex) {
			LOGD("[MP] ServerPacketType::PlayerSetProperty - Received playerIndex {} instead of {}", playerIndex, _lastSpawnedActorId);
			return true;
		}

		// Touches the player's inventory and per-round stats, which the main thread reads every frame (and the HUD
		// draws), so it must not run here on the network thread
		InvokeAsync([this]() {
			if (!_players.empty()) {
				auto* player = static_cast<RemotablePlayer*>(_players[0]);
				auto peerDesc = player->GetPeerDescriptor();
				peerDesc->PositionInRound = 0;
				peerDesc->Deaths = 0;
				peerDesc->Kills = 0;
				peerDesc->Laps = 0;
				peerDesc->LapStarted = TimeStamp::Now();
				peerDesc->TreasureCollected = 0;
				peerDesc->DeathElapsedFrames = FLT_MAX;
				peerDesc->RaceFinishOrder = 0;
				peerDesc->RaceFinishFrames = 0.0f;
				peerDesc->RaceProgress = 0.0f;
				peerDesc->SpawnedFrames = _elapsedFrames;
				_roundResults.clear();

				player->_inventory.Coins = 0;
				std::memset(player->_inventory.Gems, 0, sizeof(player->_inventory.Gems));
				std::memset(player->_inventory.WeaponAmmo, 0, sizeof(player->_inventory.WeaponAmmo));
				std::memset(player->_inventoryCheckpoint.WeaponAmmo, 0, sizeof(player->_inventoryCheckpoint.WeaponAmmo));

				player->_inventoryCheckpoint.Coins = 0;
				std::memset(player->_inventoryCheckpoint.Gems, 0, sizeof(player->_inventoryCheckpoint.Gems));
				std::memset(player->_inventory.WeaponUpgrades, 0, sizeof(player->_inventory.WeaponUpgrades));
				std::memset(player->_inventoryCheckpoint.WeaponUpgrades, 0, sizeof(player->_inventoryCheckpoint.WeaponUpgrades));

				player->_currentWeapon = WeaponType::Blaster;
				player->ApplyLevelWeaponRules();
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPlayerRespawn(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(_lastSpawnedActorId != playerIndex) {
			LOGD("[MP] ServerPacketType::PlayerRespawn - Received playerIndex {} instead of {}", playerIndex, _lastSpawnedActorId);
			return true;
		}

		float posX = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
		float posY = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
		bool reloadsLevel = (packet.ReadValue<std::uint8_t>() != 0);
		LOGD("[MP] ServerPacketType::PlayerRespawn - playerIndex: {}, x: {}, y: {}, reloadsLevel: {}", playerIndex, posX, posY, reloadsLevel);

		InvokeAsync([this, posX, posY, reloadsLevel]() {
			if (!_players.empty()) {
				auto* player = static_cast<RemotablePlayer*>(_players[0]);
				player->RespawnReloadsLevel = reloadsLevel;
				if (!player->Respawn(Vector2f(posX, posY))) {
					return;
				}
#if defined(WITH_ANGELSCRIPT)
				if (_scripts != nullptr && reloadsLevel) {
					_scripts->OnLocalLevelReload();
				}
#endif
				SendPlayerAckWarped(player->_pos, player->_speed);
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPlayerMoveInstantly(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		if (_lastSpawnedActorId != playerIndex) {
			return true;
		}

		float posX = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
		float posY = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
		float speedX = packet.ReadValueAsLE<std::int16_t>() / 512.0f;
		float speedY = packet.ReadValueAsLE<std::int16_t>() / 512.0f;
		float externalForceX = packet.ReadValueAsLE<std::int16_t>() / 512.0f;
		float externalForceY = packet.ReadValueAsLE<std::int16_t>() / 512.0f;
		float controlLossTime = 0.0f, blastHoldTime = 0.0f;
		if (packet.GetPosition() < packet.GetSize()) {
			controlLossTime = packet.ReadValueAsLE<std::uint16_t>() / 512.0f;
			blastHoldTime = packet.ReadValueAsLE<std::uint16_t>() / 512.0f;
		}

		LOGD("[MP] ServerPacketType::PlayerMoveInstantly - playerIndex: {}, x: {}, y: {}, sx: {}, sy: {}",
			playerIndex, posX, posY, speedX, speedY);

		InvokeAsync([this, posX, posY, speedX, speedY, externalForceX, externalForceY, controlLossTime, blastHoldTime]() {
			if (!_players.empty()) {
				auto* player = static_cast<RemotablePlayer*>(_players[0]);
				if (controlLossTime > 0.0f) {
					// An enemy may push again on every frame, the older position of the server would pull the player back each time
					player->ThrowAway(Vector2f(speedX, speedY), controlLossTime);
					return;
				}
				player->MoveRemotely(Vector2f(posX, posY), Vector2f(speedX, speedY), Vector2f(externalForceX, externalForceY));
				if (blastHoldTime > 0.0f) {
					player->HoldBlastSpeed(blastHoldTime);
				}
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPlayerEmitWeaponFlare(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(_lastSpawnedActorId != playerIndex) {
			LOGD("[MP] ServerPacketType::PlayerEmitWeaponFlare - Received playerIndex {} instead of {}", playerIndex, _lastSpawnedActorId);
			return true;
		}

		LOGD("[MP] ServerPacketType::PlayerEmitWeaponFlare - playerIndex: {}", playerIndex);

		InvokeAsync([this]() {
			if (!_players.empty()) {
				_players[0]->EmitWeaponFlare();
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPlayerChangeWeapon(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(_lastSpawnedActorId != playerIndex) {
			LOGD("[MP] ServerPacketType::PlayerChangeWeapon - Received playerIndex {} instead of {}", playerIndex, _lastSpawnedActorId);
			return true;
		}

		WeaponType weaponType = (WeaponType)packet.ReadValue<std::uint8_t>();
		Actors::Player::SetCurrentWeaponReason reason = (Actors::Player::SetCurrentWeaponReason)packet.ReadValue<std::uint8_t>();

		LOGD("[MP] ServerPacketType::PlayerChangeWeapon - playerIndex: {}, weaponType: {}, reason: {}", playerIndex, weaponType, reason);
		if DEATH_UNLIKELY(weaponType >= WeaponType::Count) {
			LOGW("[MP] ServerPacketType::PlayerChangeWeapon - Malformed packet");
			return true;
		}

		// SetCurrentWeapon() preloads metadata, plays a sound and updates the weapon wheel, so it has to run on the
		// main thread rather than here on the network thread
		InvokeAsync([this, weaponType, reason]() {
			if (!_players.empty()) {
				auto* remotablePlayer = static_cast<Actors::Multiplayer::RemotablePlayer*>(_players[0]);

				if (reason == Actors::Player::SetCurrentWeaponReason::AddAmmo && !PreferencesCache::SwitchToNewWeapon) {
					HandlePlayerWeaponChanged(remotablePlayer, Actors::Player::SetCurrentWeaponReason::Rollback);
					return;
				}

				remotablePlayer->ChangingWeaponFromServer = true;
				static_cast<Actors::Player*>(remotablePlayer)->SetCurrentWeapon(weaponType, reason);
				remotablePlayer->ChangingWeaponFromServer = false;
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPlayerTakeDamage(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(_lastSpawnedActorId != playerIndex) {
			LOGD("[MP] ServerPacketType::PlayerTakeDamage - Received playerIndex {} instead of {}", playerIndex, _lastSpawnedActorId);
			return true;
		}

		std::int32_t health = packet.ReadVariableInt32();
		float pushForce = packet.ReadValueAsLE<std::int16_t>() / 512.0f;

		LOGD("[MP] ServerPacketType::PlayerTakeDamage - playerIndex: {}, health: {}, pushForce: {}", playerIndex, health, pushForce);

		InvokeAsync([this, health, pushForce]() {
			if (!_players.empty()) {
				auto* player = static_cast<RemotablePlayer*>(_players[0]);
				std::int32_t amount = (health <= 0 ? INT32_MAX : player->_health - health);
				if (amount <= 0 && player->_health > 0) {
					// It's hurt anyway if it had less here, or if a bird took the hit
					player->SetHealth(std::min<std::int32_t>(health, INT32_MAX - 1) + 1);
					amount = 1;
				}
				player->TakingDamageFromServer = true;
				player->TakeDamage(amount, pushForce, true);
				player->TakingDamageFromServer = false;
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPlayerPush(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(_lastSpawnedActorId != playerIndex) {
			LOGD("[MP] ServerPacketType::PlayerPush - Received playerIndex {} instead of {}", playerIndex, _lastSpawnedActorId);
			return true;
		}

		float pushSpeedX = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
		InvokeAsync([this, pushSpeedX]() {
			if (!_players.empty()) {
				// TODO: Remove timeMult and make push speed consistent regardless of time multiplier
				float timeMult = theApplication().GetTimeMult();
				_players[0]->OnPushSolidObject(timeMult, pushSpeedX);
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPlayerActivateSpring(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(_lastSpawnedActorId != playerIndex) {
			LOGD("[MP] ServerPacketType::PlayerActivateSpring - Received playerIndex {} instead of {}", playerIndex, _lastSpawnedActorId);
			return true;
		}

		float posX = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
		float posY = packet.ReadValueAsLE<std::int32_t>() / 512.0f;
		float forceX = packet.ReadValueAsLE<std::int16_t>() / 512.0f;
		float forceY = packet.ReadValueAsLE<std::int16_t>() / 512.0f;
		std::uint8_t flags = packet.ReadValue<std::uint8_t>();
		InvokeAsync([this, posX, posY, forceX, forceY, flags]() {
			if (!_players.empty()) {
				bool removeSpecialMove = false;
				_players[0]->OnHitSpring(Vector2f(posX, posY), Vector2f(forceX, forceY), (flags & 0x01) == 0x01, (flags & 0x02) == 0x02, removeSpecialMove);
				if (removeSpecialMove) {
					_players[0]->_controllable = true;
					_players[0]->EndDamagingMove();
				}
			}
		});
		return true;
	}

	bool MpLevelHandler::HandleServerPacketPlayerWarpIn(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		std::uint32_t playerIndex = packet.ReadVariableUint32();
		if DEATH_UNLIKELY(_lastSpawnedActorId != playerIndex) {
			LOGD("[MP] ServerPacketType::PlayerWarpIn - Received playerIndex {} instead of {}", playerIndex, _lastSpawnedActorId);
			return true;
		}

		ExitType exitType = (ExitType)packet.ReadValue<std::uint8_t>();
		LOGD("[MP] ServerPacketType::PlayerWarpIn - playerIndex: {}, exitType: 0x{:.2x}", playerIndex, exitType);

		InvokeAsync([this, exitType]() {
			if (!_players.empty()) {
				auto* player = static_cast<RemotablePlayer*>(_players[0]);
				player->WarpIn(exitType);
			}
		});
		return true;
	}

	String MpLevelHandler::GetAssetFullPath(AssetType type, StringView path, StaticArrayView<Uuid::Size, Uuid::Type> remoteServerId, bool forWrite)
	{
		if (!Formats::LevelFile::IsSafeTileSetPath(path)) {
			// A client has to stay inside the directory of the downloads, and a server would send any of its files to everybody
			LOGW("Refused asset \"{}\" with unsafe path", path);
			return {};
		}

		const auto& resolver = ContentResolver::Get();
		auto pathNormalized = fs::ToNativeSeparators(path);

		switch (type) {
			case AssetType::Level: {
				String fullPath;
				if (remoteServerId) {
					fullPath = NetworkManager::GetDownloadedAssetPath(remoteServerId, String(path + ".j2l"_s));
				}
				if (!forWrite && !fs::IsReadableFile(fullPath)) {
					fullPath = resolver.FindContentFile(fs::CombinePath("Episodes"_s, String(pathNormalized + ".j2l"_s)));
				}
				return fullPath;
			}
			case AssetType::TileSet: {
				String fullPath;
				if (remoteServerId) {
					fullPath = NetworkManager::GetDownloadedAssetPath(remoteServerId, String(path + ".j2t"_s));
				}
				if (!forWrite && !fs::IsReadableFile(fullPath)) {
					fullPath = ContentResolver::Get().FindTileSet(path);
				}
				return fullPath;
			}
			case AssetType::Music: {
				String fullPath;
				if (remoteServerId) {
					fullPath = NetworkManager::GetDownloadedAssetPath(remoteServerId, path);
				}
				if (!forWrite && !fs::IsReadableFile(fullPath)) {
					fullPath = ContentResolver::Get().FindMusic(path);
				}
				return fullPath;
			}
			case AssetType::Script: {
				return GetScriptAssetFullPath(path, path, remoteServerId, forWrite);
			}
			default: {
				return {};
			}
		}
	}

	static StringView GetLevelDirectory(StringView levelName)
	{
		StringView found = levelName.findLastAny("/\\"_s);
		return (found != nullptr ? levelName.prefix(found.begin()) : StringView());
	}

	String MpLevelHandler::GetScriptAssetPath(StringView levelName, StringView fileName)
	{
		String name = fileName;
		for (char& c : name) {
			if (c == '\\') {
				c = '/';
			}
		}
		StringView levelDir = GetLevelDirectory(levelName);
		return (levelDir.empty() ? name : String(levelDir + "/"_s + name));
	}

	String MpLevelHandler::GetScriptAssetFullPath(StringView levelName, StringView assetPath, StaticArrayView<Uuid::Size, Uuid::Type> remoteServerId, bool forWrite, bool downloadedOnly)
	{
		if (!Formats::LevelFile::IsSafeTileSetPath(assetPath)) {
			return {};
		}

		const auto& resolver = ContentResolver::Get();
		String fullPath;
		if (remoteServerId) {
			// Scripts read the original levels, they are kept apart from the converted ones - a script can read the very level
			// it belongs to, both have the same path then
			bool isOriginalLevel = StringUtils::equalsIgnoreCase(fs::GetExtension(assetPath), "j2l"_s);
			fullPath = NetworkManager::GetDownloadedAssetPath(remoteServerId, isOriginalLevel ? String("~Original/"_s + assetPath) : String(assetPath));
			if (forWrite) {
				return fullPath;
			}
			fullPath = fs::FindPathCaseInsensitive(fullPath);
			if (fs::IsReadableFile(fullPath)) {
				return fullPath;
			}
		}
		if (forWrite || downloadedOnly) {
			return {};
		}

		if (assetPath.hasPrefix('~')) {
			// Only a mutator has its files apart
			return MutatorCatalog::FindAsset(assetPath);
		}

		// Where the scripts of the level find it on this machine: next to the level, among the files of its pack, in the
		// content, then among the files of the original game. Levels next to it are converted ones, scripts read only the
		// original ones (see LevelScriptLoader::FindScriptFilePath()).
		if (!StringUtils::equalsIgnoreCase(fs::GetExtension(assetPath), "j2l"_s)) {
			fullPath = resolver.FindContentFile(fs::CombinePath("Episodes"_s, fs::ToNativeSeparators(assetPath)));
			if (fs::IsReadableFile(fullPath)) {
				return fullPath;
			}
		}
		StringView levelDir = GetLevelDirectory(levelName);
		StringView fileName = (!levelDir.empty() && assetPath.size() > levelDir.size() && assetPath.hasPrefix(levelDir) &&
			(assetPath[levelDir.size()] == '/' || assetPath[levelDir.size()] == '\\') ? assetPath.exceptPrefix(levelDir.size() + 1) : assetPath);
#if defined(WITH_LEVEL_PACKS)
		if (!levelName.empty()) {
			fullPath = LevelPacks::LevelPackLibrary::Get().FindOriginalFile(levelName, fileName);
			if (!fullPath.empty() && fs::IsReadableFile(fullPath)) {
				return fullPath;
			}
		}
#endif
		fullPath = resolver.FindContentFile(fs::ToNativeSeparators(fileName));
		if (fs::IsReadableFile(fullPath)) {
			return fullPath;
		}
		fullPath = fs::FindPathCaseInsensitive(fs::CombinePath(resolver.GetSourcePath(), fs::ToNativeSeparators(fileName)));
		return (fs::IsReadableFile(fullPath) ? fullPath : String());
	}

	String MpLevelHandler::GetScriptStagingDirectory() const
	{
		if (_isServer) {
			return {};
		}
		return fs::CombinePath({ ContentResolver::Get().GetCachePath(), "Staging"_s, NetworkManager::GetServerDirectoryName(_networkManager->GetServerConfiguration().UniqueServerID) });
	}

	String MpLevelHandler::FindScriptAsset(StringView fileName, bool downloadedOnly, StringView mutatorName) const
	{
		if (_isServer) {
			return {};
		}
		auto& serverId = _networkManager->GetServerConfiguration().UniqueServerID;
		String assetPath = (mutatorName.empty() ? GetScriptAssetPath(_levelName, fileName) : MutatorCatalog::GetAssetPath(mutatorName, fileName));
		String fullPath = GetScriptAssetFullPath(_levelName, assetPath, serverId, false, true);
		if (fullPath.empty()) {
			// A sound in a format of music is offered as music, which isn't downloaded to the directory of the level
			fullPath = GetScriptAssetFullPath({}, GetScriptAssetPath({}, fileName), serverId, false, true);
		}
		if (fullPath.empty() && !downloadedOnly) {
			fullPath = GetScriptAssetFullPath(_levelName, assetPath, serverId);
		}
		return fullPath;
	}

	void MpLevelHandler::LoadLevelScripts(StringView fullPath)
	{
#if defined(WITH_ANGELSCRIPT)
		// Only the script the server offered, the downloaded one or the same one found here
		if (!_isServer) {
			String scriptPath;
			if (_networkManager->IsLevelScriptOffered()) {
				StringView levelName = _levelName;
				StringView levelDir = GetLevelDirectory(levelName);
				scriptPath = FindScriptAsset(String((levelDir.empty() ? levelName : levelName.exceptPrefix(levelDir.size() + 1)) + ".j2as"_s));
				if (scriptPath.empty()) {
					LOGW("Script of level \"{}\" offered by the server was not found", _levelName);
				}
			}
			// Without a script of its own, the level can still have mutators
			LevelHandler::LoadLevelScripts(scriptPath);
			return;
		}
#endif
		LevelHandler::LoadLevelScripts(fullPath);
	}

	void MpLevelHandler::CollectMutators(SmallVectorImpl<Scripting::ScriptMutator>& mutators)
	{
#if defined(WITH_ANGELSCRIPT)
		// A local game can be saved and it goes back to checkpoints, only the script of the level is a part of that
		if (_isLocalSession) {
			return;
		}
		SmallVector<String, 0> names;
		if (_isServer) {
			MutatorCatalog::Combine({}, _networkManager->GetServerConfiguration().Mutators, names);
		} else {
			// The place in the list is the ID, it's empty for those the server couldn't load
			names = _networkManager->GetServerConfiguration().Mutators;
		}
		for (std::size_t i = 0; i < names.size() && i < MutatorCatalog::MaxCount; i++) {
			StringView name = names[i];
			if (name.empty()) {
				continue;
			}
			Scripting::ScriptMutator mutator;
			mutator.Name = fs::GetFileName(name);
			mutator.ID = std::uint32_t(i + 1);
			if (_isServer) {
				if (!MutatorCatalog::TryFind(name, mutator.Path, mutator.PackPath)) {
					LOGE("Mutator \"{}\" was not found", name);
					_console->WriteLine(UI::MessageLevel::Error, format("Mutator \"{}\" was not found", name));
					continue;
				}
			} else {
				mutator.Path = FindScriptAsset(mutator.Name, false, mutator.Name);
				if (mutator.Path.empty()) {
					LOGW("Mutator \"{}\" offered by the server was not found", name);
					continue;
				}
			}
			bool isLoaded = false;
			for (const Scripting::ScriptMutator& other : mutators) {
				// Scripts know the modules by these names
				isLoaded |= MutatorCatalog::IsSame(other.Name, mutator.Name);
			}
			if (isLoaded) {
				LOGW("Mutator \"{}\" is ignored, there's another one of the same name", name);
				continue;
			}
			mutators.push_back(Death::move(mutator));
		}
#endif
	}

	LevelLoadOptions MpLevelHandler::GetLevelLoadOptions() const
	{
		// The events marked as multiplayer-only are present in every multiplayer session, local splitscreen included
		LevelLoadOptions options = LevelHandler::GetLevelLoadOptions();
		options.Multiplayer = true;
		return options;
	}

	void MpLevelHandler::AttachComponents(LevelDescriptor&& descriptor)
	{
		LevelHandler::AttachComponents(Death::move(descriptor));

		// Lives are limited only in local cooperation, extra ones would be useless online
		_eventSpawner.SetExtraLivesReplaced(!IsLocalSession() && GetGameMode() == MpGameMode::Cooperation);

		// Reset minimap geometry for both server and client (the client repopulates it from a server packet,
		// or leaves it empty so no minimap is shown when the new level has no track)
		_orderedRaceCheckpoints.clear();
		_raceStartMarkers.clear();
		_raceCheckpoints.clear();
		_raceCheckpointsOrdered = false;
		_minimapBoundsMin = Vector2i(0, 0);
		_minimapBoundsMax = Vector2i(0, 0);

		if (_isServer) {
			// The spawn points and the track below are made of the events the mode has
			ActivateDifficultyEvents(_networkManager->GetServerConfiguration().GameMode);

			// Cache all possible multiplayer spawn points (if it's not coop level)
			_multiplayerSpawnPoints.clear();
			_totalTreasureCount = 0;

			_eventMap->ForEachEvent([this](Events::EventMap::EventTile& e, std::int32_t x, std::int32_t y) {
				if (e.Event == EventType::LevelStartMultiplayer) {
					_multiplayerSpawnPoints.emplace_back(Vector2f(x * Tiles::TileSet::DefaultTileSize, y * Tiles::TileSet::DefaultTileSize - 8), e.EventParams[0]);
				} else if (e.Event == EventType::Gem) {
					// GemStomp event is not counted, because it's difficult to find
					std::uint8_t gemType = (std::uint8_t)(e.EventParams[0] & 0x03);
					std::int32_t count = GetTreasureWeight(gemType);
					_totalTreasureCount += count;
				} else if (e.Event == EventType::GemGiant) {
					// Giant gem randowly spawns between 5 and 12 red gems, so use 8 as average
					_totalTreasureCount += 8 * GetTreasureWeight(0);
				} else if (e.Event == EventType::GemRing) {
					// Red gems if the ring has no content set
					EventType content = (EventType)(e.EventParams[2] | (e.EventParams[3] << 8));
					if (content == EventType::Empty || content == EventType::Gem) {
						std::uint8_t gemType = (content == EventType::Gem ? (e.EventParams[4] & 0x03) : 0);
						_totalTreasureCount += (e.EventParams[0] > 0 ? e.EventParams[0] : 8) * GetTreasureWeight(gemType);
					}
				} else if (e.Event == EventType::CrateGem || e.Event == EventType::BarrelGem) {
					std::int32_t count = e.EventParams[0] * GetTreasureWeight(0) +
										 e.EventParams[1] * GetTreasureWeight(1) +
										 e.EventParams[2] * GetTreasureWeight(2) +
										 e.EventParams[3] * GetTreasureWeight(3);
					_totalTreasureCount += count;
				}
				return true;
			}, true);	// Off-grid ones too, with the tile their position is in

			const auto& serverConfig = _networkManager->GetServerConfiguration();

			if (IsTrackNeeded()) {
				BuildTrackCheckpoints();
			}
			// Capture The Flag bases/flags are (re)built at round start in ResetAllPlayerStats(), not here: at level
			// load no client is connected yet, so spawning now would only reach late joiners via the per-peer sync

			if (serverConfig.GameMode == MpGameMode::Cooperation) {
				_eventMap->ForEachEvent([](Events::EventMap::EventTile& e, std::int32_t x, std::int32_t y) {
					if (e.Event == EventType::AirboardGenerator) {
						// Shorten delay time of all airboard generators
						// TODO: Reset it back when starting a different mode
						if (e.EventParams[0] > 4) {
							e.EventParams[0] = 4;
						}
					}
					return true;
				}, true);
			}
		} else {
			// Change InstantDeathPit to FallForever, because player health is managed by the server
			if (_eventMap->GetPitType() == PitType::InstantDeathPit) {
				_eventMap->SetPitType(PitType::FallForever);
			}

			_eventMap->ForEachEvent([](Events::EventMap::EventTile& e, std::int32_t x, std::int32_t y) {
				switch (e.Event) {
					case EventType::WarpOrigin:
					case EventType::ModifierHurt:
					case EventType::ModifierDeath:
					case EventType::ModifierLimitCameraView:
					case EventType::AreaEndOfLevel:
					case EventType::AreaActivateBoss:
					case EventType::AreaFlyOff:
					case EventType::AreaRevertMorph:
					case EventType::AreaMorphToFrog:
					case EventType::AreaNoFire:
					case EventType::TriggerZone:
					case EventType::RollingRockTrigger:
						// These events are handled on server-side only (AreaCallback runs here too, for the player of this client)
						e.Event = EventType::Empty;
						break;
				}
				return true;
			}, true);
		}
	}

	std::unique_ptr<UI::HUD> MpLevelHandler::CreateHUD()
	{
		return std::make_unique<UI::Multiplayer::MpHUD>(this);
	}

	LevelHandler::ViewportSetup MpLevelHandler::GetViewportSetup(std::int32_t width, std::int32_t height)
	{
		using Rendering::UpscaleRenderPass;

		ViewportSetup setup = LevelHandler::GetViewportSetup(width, height);
		_appliedWorldViewBound = GetWorldViewBound();
#if defined(WITH_EDITOR)
		// The level editor shows and reveals a play-test at the size of the game view
		if (IsEditorPlayTest()) {
			return setup;
		}
#endif
		Vector2i bound = Vector2i(DefaultWidth, DefaultHeight);
		if constexpr (UpscaleRenderPass::HasExtendedView) {
			bound = GetWorldViewBound();
		}
		setup.SceneBound = bound;
		if (_isLocalSession) {
			// Everybody shares the screen, as in a single-player game
			if (bound != Vector2i(DefaultWidth, DefaultHeight)) {
				setup.SceneSize = UpscaleRenderPass::CalculateViewSize(width, height, bound.X, bound.Y);
				setup.GameArea = UpscaleRenderPass::CalculateGameArea(setup.SceneSize, GetLocalMaxViewAspect());
			}
		} else if constexpr (UpscaleRenderPass::HasExtendedView) {
			// Online, wider than 16:9 never shows more - a little wider shows fewer rows, a lot wider gets bars at the sides
			float maxAspect = std::min(UpscaleRenderPass::MaxFillAspect, GetMaxViewAspect());
			setup.SceneSize = UpscaleRenderPass::CalculateFairViewSize(width, height, bound.X, bound.Y, maxAspect);
			setup.GameArea = UpscaleRenderPass::CalculateGameArea(setup.SceneSize, maxAspect);
		} else {
			// The interface shares the view with the world here, so a display wider than 16:9 gets bars at the sides
			setup.GameArea = UpscaleRenderPass::CalculateGameArea(setup.SceneSize, UpscaleRenderPass::StandardAspect);
		}
		return setup;
	}

	Vector2i MpLevelHandler::CalculateMaxWorldViewSize() const
	{
		// The server activates the events around the remote players too, whose views it doesn't know
		Vector2i size = LevelHandler::CalculateMaxWorldViewSize();
		if (_isServer && !_isLocalSession) {
			Vector2i bound = GetWorldViewBound();
			size.X = std::max(size.X, bound.X);
			size.Y = std::max(size.Y, bound.Y);
		}
		return size;
	}

	bool MpLevelHandler::CanReleaseViewTransition() const
	{
		return (LevelHandler::CanReleaseViewTransition() && (_inGameLobby == nullptr || !_inGameLobby->IsVisible()));
	}

	bool MpLevelHandler::IsCooperativeGame() const
	{
		return (_networkManager->GetServerConfiguration().GameMode == MpGameMode::Cooperation);
	}

	Vector2i MpLevelHandler::GetWorldViewBound() const
	{
		using Rendering::UpscaleRenderPass;

		if (!IsExtendedViewAllowed()) {
			return Vector2i(DefaultWidth, DefaultHeight);
		}
		Vector2i bound = Vector2i(UpscaleRenderPass::ExtendedViewWidth, UpscaleRenderPass::ExtendedViewHeight);
		// A level script may limit it, but never below the default view
		Vector2i maxViewSize = GetMaxViewSize();
		if (maxViewSize.X > 0 && maxViewSize.Y > 0) {
			bound.X = std::clamp(maxViewSize.X, DefaultWidth, bound.X);
			bound.Y = std::clamp(maxViewSize.Y, DefaultHeight, bound.Y);
		}
		return bound;
	}

	void MpLevelHandler::SpawnPlayers(const LevelInitialization& levelInit)
	{
		if (!_isServer) {
			// Player spawning is delayed/controlled by server
			_hud = CreateHUD();
			return;
		}

		const auto& serverConfig = _networkManager->GetServerConfiguration();

		for (std::int32_t i = 0; i < std::int32_t(arraySize(levelInit.PlayerCarryOvers)); i++) {
			if (levelInit.PlayerCarryOvers[i].Type == PlayerType::None) {
				continue;
			}

			PlayerType playerType = levelInit.PlayerCarryOvers[i].Type;
			Vector2f spawnPosition = GetSpawnPoint(playerType);

			// Each local player gets its own peer descriptor so teams, scores, kills and laps are tracked separately.
			// In online sessions there is only the single host player (index 0 == LocalPeer); local splitscreen
			// registers one local descriptor per player index.
			auto peerDesc = _networkManager->AddLocalPlayer(i);
			// Local players carry over through levelInit (ReceiveLevelCarryOver below), so make sure a leftover
			// descriptor snapshot can't be applied on top of it by MpPlayer::OnActivatedAsync
			peerDesc->HasCarryOver = false;
			// A player who chose to spectate keeps spectating in the next level, the same as a remote player does (see
			// SynchronizePeers()) - a spectate mode forced in the previous level was already cleared in Initialize()
			bool isSpectating = ((peerDesc->IsSpectating & SpectateMode::Mask) != SpectateMode::None);
			// Checked against the tileset rather than applied blind - see LevelHandler::FindClearSpawnPosition(),
			// which the single-player path shares. This is the path **local splitscreen co-op actually takes**,
			// the menu selecting it through `LocalMultiplayerGameMode`, and its 30 px lift buried the second
			// player in the ceiling wherever a level starts in a tight space. Reported on `rescue/colon2`,
			// and it survived a fix to the other handler entirely because a `/level` start does not come
			// through here at all - the two paths are reached by different routes and look alike.
			Vector2f playerPos = FindClearSpawnPosition(spawnPosition, Vector2f((float)(i * 30), (float)(-i * 30)));
			std::shared_ptr<Actors::Multiplayer::LocalPlayerOnServer> player = std::make_shared<Actors::Multiplayer::LocalPlayerOnServer>(peerDesc);
			std::uint8_t playerParams[2] = { (std::uint8_t)(isSpectating ? PlayerType::Spectate : playerType), (std::uint8_t)i };
			player->OnActivated(Actors::ActorActivationDetails(
				this,
				Vector3i((std::int32_t)playerPos.X, (std::int32_t)playerPos.Y, PlayerZ - i),
				playerParams
			));
			if (isSpectating) {
				// A spectator keeps its zero health (see Player::OnActivatedAsync())
				player->_controllableExternal = true;
			} else {
				player->_controllableExternal = _controllableExternal;
				ApplyInitialHealth(player.get());
			}

			// The character the player plays as, which a spectator's actor is not - it used to be overwritten by one
			// carried over from a spectator, so leaving the spectate mode later spawned another spectator actor
			if (playerType != PlayerType::Spectate) {
				peerDesc->PreferredPlayerType = playerType;
			}
			peerDesc->LevelState = PeerLevelState::PlayerSpawned;
			peerDesc->LapsElapsedFrames = _elapsedFrames;
			peerDesc->LapStarted = TimeStamp::Now();
			peerDesc->PlayerName = PreferencesCache::GetEffectivePlayerName();
			// Every local player has its own color, remote clients see it too (sent via MarkRemoteActorAsPlayer)
			peerDesc->FurColor = PreferencesCache::PlayerFurColors[std::min<std::int32_t>(i, PreferencesCache::MaxPlayerFurColors - 1)];

			Actors::Multiplayer::LocalPlayerOnServer* ptr = player.get();
			_players.push_back(ptr);
			AddActor(player);
			AssignViewport(ptr);

			ptr->ReceiveLevelCarryOver(levelInit.LastExitType, levelInit.PlayerCarryOvers[i]);

			if (!isSpectating) {
				// The player is invulnerable for a short time after spawning
				ptr->SetInvulnerability(serverConfig.SpawnInvulnerableSecs * FrameTimer::FramesPerSecond, Actors::Player::InvulnerableType::Blinking);
			}
		}

		ApplyGameModeToAllPlayers(serverConfig.GameMode);

		_hud = CreateHUD();
		_hud->BeginFadeIn((levelInit.LastExitType & ExitType::FastTransition) == ExitType::FastTransition);
	}

	std::shared_ptr<Actors::Player> MpLevelHandler::CreateResumablePlayer(std::int32_t index)
	{
		// Restoring a resumable (local cooperative) session: give each player its own local peer descriptor and create
		// it as a LocalPlayerOnServer, mirroring SpawnPlayers(). The player's state is restored afterwards by the base
		// from the saved game.
		auto peerDesc = _networkManager->AddLocalPlayer(index);
		// The state is restored from the stream by the base, so a leftover descriptor snapshot must not be applied
		peerDesc->HasCarryOver = false;
		peerDesc->LevelState = PeerLevelState::PlayerSpawned;
		peerDesc->LapsElapsedFrames = _elapsedFrames;
		peerDesc->LapStarted = TimeStamp::Now();
		peerDesc->PlayerName = PreferencesCache::GetEffectivePlayerName();
		peerDesc->FurColor = PreferencesCache::PlayerFurColors[std::min<std::int32_t>(index, PreferencesCache::MaxPlayerFurColors - 1)];
		return std::make_shared<Actors::Multiplayer::LocalPlayerOnServer>(peerDesc);
	}

	void MpLevelHandler::PrepareNextLevelInitialization(LevelInitialization& levelInit)
	{
		LevelHandler::PrepareNextLevelInitialization(levelInit);

		// Weapons and the score of a competitive round don't belong to the next one, whatever its mode is
		bool keepsProgression = KeepsProgression();

		if (_isServer) {
			// The base fills the carry-overs in the order of the player list, but SpawnPlayers() hands them out to the
			// local players by index, and a player that was respawned (spectate mode, a change of character, a finished
			// race) moved to the end of that list. The host's own carry-over then landed in a slot of a remote player,
			// whose carry-over is always empty, and came back in the next level as a separate local player - or didn't
			// come back at all past the fourth player. They're placed by the index of each local player instead.
			for (auto& carryOver : levelInit.PlayerCarryOvers) {
				carryOver = {};
			}
			for (auto* player : _players) {
				auto* mpPlayer = static_cast<MpPlayer*>(player);
				auto peerDesc = mpPlayer->GetPeerDescriptor();
				std::int32_t index = mpPlayer->_playerIndex;
				if (peerDesc == nullptr || peerDesc->RemotePeer || index < 0 || index >= std::int32_t(arraySize(levelInit.PlayerCarryOvers))) {
					continue;
				}

				PlayerCarryOver carryOver = mpPlayer->PrepareLevelCarryOver();
				if (carryOver.Type == PlayerType::Spectate) {
					// A spectator's actor is not a character, the one chosen before spectating carries over instead,
					// and SpawnPlayers() makes a spectator of it again if the player still spectates
					PlayerType preferredType = peerDesc->PreferredPlayerType;
					carryOver.Type = (preferredType == PlayerType::Jazz || preferredType == PlayerType::Spaz || preferredType == PlayerType::Lori
						? preferredType : PlayerType::Jazz);
				}
				if (!keepsProgression) {
					PlayerCarryOver previous = carryOver;
					carryOver = {};
					carryOver.Type = previous.Type;
					// A player without any wouldn't come back after its first death in a local session
					carryOver.Lives = (_isLocalSession ? PlayerCarryOver::InfiniteLives : previous.Lives);
				}
				levelInit.PlayerCarryOvers[index] = carryOver;
			}
		}

		// Online co-op: capture each remote player's state into its (persistent) peer descriptor so weapons,
		// lives, score and gems carry over to the next level - the host already carries over via levelInit.
		// The snapshot is applied on (re)spawn in PlayerOnServer::OnActivatedAsync.
		if (_isServer) {
			for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
				if (!peerDesc->RemotePeer) {
					continue;
				}
				if (!keepsProgression) {
					// Also of a player who came back in the round and still loads the level
					peerDesc->HasCarryOver = false;
				} else if (peerDesc->Player != nullptr) {
					// Call the base implementation explicitly: RemotePlayerOnServer::PrepareLevelCarryOver() is
					// overridden to return an empty struct (so remotes stay out of levelInit's local-spawn list),
					// but the server does track the real score/lives/weapons/gems for it, so capture those here.
					peerDesc->CarryOver = peerDesc->Player->Player::PrepareLevelCarryOver();
					peerDesc->HasCarryOver = true;
				}
			}
		}
	}

	bool MpLevelHandler::KeepsProgression() const
	{
		// The mode in the configuration can be of the next round already
		MpGameMode gameMode = (_gameMode != nullptr ? _gameMode->GetMode() : _networkManager->GetServerConfiguration().GameMode);
		return (gameMode == MpGameMode::Cooperation);
	}

	bool MpLevelHandler::IsCheatingAllowed(Actors::Player* player)
	{
		if (!_isServer) {
			// Cheats are always applied by the server, clients only forward the command to it
			return false;
		}

		auto& serverConfig = _networkManager->GetServerConfiguration();
		if (!serverConfig.AllowCheats && !PreferencesCache::AllowCheats) {
			return false;
		}

		// Admins can already change the level, kick and kill players, so they are trusted with cheats in any
		// game mode - everybody else only in Cooperation, where cheating doesn't affect other players' standing
		if (IsPlayerAdmin(player)) {
			return true;
		}

		return (serverConfig.GameMode == MpGameMode::Cooperation);
	}

	std::uint64_t MpLevelHandler::GetAntiCheatTimeMs()
	{
		Clock& c = nCine::clock();
		return c.Now() * 1000 / c.GetFrequency();
	}

	float MpLevelHandler::GetMaxPlausibleSpeed() const
	{
		// Per axis, and it depends on the physics: Reforged clamps the speed to 16 and boosted states stay well under 32,
		// but a sucker tube is allowed up to the limit of the original in both modes.
		// Outside Reforged, both axes are clamped to the original's own limit (37.33, which a blue spring reaches on either
		// axis), a pole assigns its launch bonus on top of what the player arrived with for the one tick before that
		// clamp, and Lori's sidekick (49.29) is exempt from it but stays under both.
		constexpr float MaxPlausibleSpeedReforged = Actors::Player::LegacyVerticalSpeedLimit + 1.0f;
		constexpr float MaxPlausibleSpeedLegacy = Actors::Player::LegacyVerticalSpeedLimit + Actors::Player::LegacyPoleLaunchBonus + 1.0f;
		return (IsReforged() ? MaxPlausibleSpeedReforged : MaxPlausibleSpeedLegacy);
	}

	void MpLevelHandler::ReportCheatViolation(const Peer& peer, PeerDescriptor& peerDesc, CheatViolation type, float weight, StringView details)
	{
		auto& antiCheat = peerDesc.AntiCheat;
		if (antiCheat.Kicked || _networkManager->GetServerConfiguration().AntiCheat == AntiCheatMode::Disabled) {
			return;
		}

		std::uint64_t nowMs = GetAntiCheatTimeMs();
		if (antiCheat.SuspicionUpdatedMs != 0) {
			float elapsedSecs = (nowMs - antiCheat.SuspicionUpdatedMs) / 1000.0f;
			antiCheat.Suspicion = std::max(antiCheat.Suspicion - elapsedSecs * PeerDescriptor::SuspicionDecayPerSec, 0.0f);
		}
		antiCheat.SuspicionUpdatedMs = nowMs;

		if (antiCheat.Suspicion <= 0.0f) {
			// Everything before has been forgiven, so a new incident starts
			antiCheat.IncidentStartMs = nowMs;
			antiCheat.IncidentViolations = 0;
			antiCheat.Notified = false;
		}

		// Updates of a player with a slow connection are the most likely to look implausible, so they weigh in less
		std::uint32_t rttMs = _networkManager->GetRoundTripTimeMs(peer);
		if (rttMs >= 400) {
			weight *= 0.5f;
		} else if (rttMs >= 200) {
			weight *= 0.75f;
		}

		antiCheat.Suspicion += weight;
		antiCheat.IncidentViolations++;

		StringView typeName;
		switch (type) {
			case CheatViolation::ImplausibleSpeed: typeName = "Implausible speed"_s; break;
			case CheatViolation::ImplausibleMovement: typeName = "Implausible movement"_s; break;
			case CheatViolation::PassedThroughWall: typeName = "Passed through a wall"_s; break;
			case CheatViolation::Flying: typeName = "Flying"_s; break;
			case CheatViolation::ClockSpeedup: typeName = "Sped up game clock"_s; break;
			case CheatViolation::ShortTeleport: typeName = "Teleported a short distance"_s; break;
			case CheatViolation::MovedFrozen: typeName = "Moved while frozen"_s; break;
			case CheatViolation::WithheldUpdates: typeName = "Withheld its position"_s; break;
			case CheatViolation::WarpMismatch: typeName = "Warp acknowledged at a wrong position"_s; break;
			default: typeName = "Unknown violation"_s; break;
		}

		std::uint64_t incidentMs = nowMs - antiCheat.IncidentStartMs;
		std::int32_t playerIndex = (peerDesc.Player != nullptr ? (std::int32_t)peerDesc.Player->_playerIndex : -1);

		// Stage 1: Every violation is logged, nothing else happens until there is more evidence
		LOGW("[AC] {} from player {} \"{}\" [{}] ({}) - suspicion {:.1f}, {} violation(s) in {} s, ping {} ms",
			typeName, playerIndex, peerDesc.PlayerName, peer, details, antiCheat.Suspicion, antiCheat.IncidentViolations,
			incidentMs / 1000, rttMs);

		char message[256];

		// Stage 3: Only sustained evidence gets the player kicked - a high suspicion made of several violations over
		// a longer time, so neither a single huge desync nor a short burst of them is enough
		if (antiCheat.Suspicion >= AntiCheatKickThreshold && antiCheat.IncidentViolations >= AntiCheatKickMinViolations &&
			incidentMs >= AntiCheatKickMinIncidentMs) {
			auto& serverConfig = _networkManager->GetServerConfiguration();
			if (serverConfig.AntiCheatKick && !peerDesc.IsAdmin() && peer.IsValid()) {
				antiCheat.Kicked = true;

				LOGW("[AC] Player {} \"{}\" [{}] kicked - cheating detected ({}, suspicion {:.1f})",
					playerIndex, peerDesc.PlayerName, peer, typeName, antiCheat.Suspicion);

				std::size_t length = formatInto(message, "\f[c:#d0705d]{}\f[/c] was kicked by the anti-cheat ({})", peerDesc.PlayerName, typeName);
				NotifyConsoleAndAdmins(peer, { message, length });

				_networkManager->RememberSuspicion(peerDesc, antiCheat.Suspicion, true);
				_networkManager->Kick(peer, Reason::CheatingDetected);
				return;
			}
		}

		// Stage 2: A high suspicion is reported to the server console and the admins, repeated while it lasts
		if (antiCheat.Suspicion >= AntiCheatNotifyThreshold && (!antiCheat.Notified || nowMs - antiCheat.NotifiedMs >= AntiCheatNotifyIntervalMs)) {
			antiCheat.Notified = true;
			antiCheat.NotifiedMs = nowMs;

			std::size_t length = formatInto(message, "\f[c:#d0705d]{}\f[/c] is suspected of cheating ({}, {} violations in {} s)",
				peerDesc.PlayerName, typeName, antiCheat.IncidentViolations, incidentMs / 1000);
			NotifyConsoleAndAdmins(peer, { message, length });
		}
	}

	void MpLevelHandler::CheckClientClockDrift(const Peer& peer, PeerDescriptor& peerDesc, std::uint64_t clientNowMs, std::uint64_t serverNowMs)
	{
		// A speed hack usually speeds up the whole clock of the game, the timestamps it sends included, so they progress
		// faster than the time on the server. The difference of both clocks is taken as the minimum over a window, which
		// filters out the latency and jitter, and compared with the previous window - it stays the same for an honest
		// client (a slower one only raises it), but a sped up client lowers it by the time it gained.
		auto& antiCheat = peerDesc.AntiCheat;
		std::int64_t offset = (std::int64_t)serverNowMs - (std::int64_t)clientNowMs;

		if (antiCheat.ClockWindowStartMs == 0) {
			antiCheat.ClockWindowStartMs = serverNowMs;
			antiCheat.ClockWindowMinOffset = offset;
			return;
		}

		antiCheat.ClockWindowMinOffset = std::min(antiCheat.ClockWindowMinOffset, offset);
		if (serverNowMs - antiCheat.ClockWindowStartMs < AntiCheatClockWindowMs) {
			return;
		}

		if (_networkManager->GetServerConfiguration().AntiCheat != AntiCheatMode::Strict) {
			// A connection that suddenly gets better looks the same for a moment, so only the time that can't be explained
			// by any latency counts. The base is taken anew after that, so it has to be gained again every time.
			if (antiCheat.ClockBaseOffset == INT64_MAX || serverNowMs - antiCheat.ClockBaseMs >= AntiCheatClockBaseMs) {
				antiCheat.ClockBaseOffset = antiCheat.ClockWindowMinOffset;
				antiCheat.ClockBaseMs = serverNowMs;
			}
			std::int64_t gainMs = antiCheat.ClockBaseOffset - antiCheat.ClockWindowMinOffset;
			if (gainMs >= AntiCheatClockMaxGainMs) {
				char details[64];
				std::size_t length = formatInto(details, "client clock gained {} ms in {} s", gainMs, (serverNowMs - antiCheat.ClockBaseMs) / 1000);
				antiCheat.ClockBaseOffset = antiCheat.ClockWindowMinOffset;
				antiCheat.ClockBaseMs = serverNowMs;
				ReportCheatViolation(peer, peerDesc, CheatViolation::ClockSpeedup, 4.0f, { details, length });
			}
		} else if (antiCheat.ClockPrevMinOffset != INT64_MAX) {
			std::int64_t driftMs = antiCheat.ClockPrevMinOffset - antiCheat.ClockWindowMinOffset;
			if (driftMs > AntiCheatClockDriftToleranceMs) {
				char details[64];
				std::size_t length = formatInto(details, "client clock gained {} ms in {} s", driftMs, AntiCheatClockWindowMs / 1000);
				ReportCheatViolation(peer, peerDesc, CheatViolation::ClockSpeedup, std::clamp(driftMs / 1000.0f, 1.0f, 4.0f), { details, length });
			}
		}

		antiCheat.ClockPrevMinOffset = antiCheat.ClockWindowMinOffset;
		antiCheat.ClockWindowMinOffset = INT64_MAX;
		antiCheat.ClockWindowStartMs = serverNowMs;
	}

	void MpLevelHandler::ReportMoveViolation(const Peer& peer, PeerDescriptor& peerDesc, const MovementVerdict& verdict, Vector2f from, Vector2f to, std::uint64_t nowMs, float maxWeight)
	{
		// Not the current time, updates that already wait for the main thread arrived before it
		peerDesc.AntiCheat.MoveViolationMs = nowMs;

		CheatViolation type;
		float weight;
		char details[96];
		std::size_t length;
		switch (verdict.Violation) {
			default:
			case MovementViolation::TooFast:
				type = CheatViolation::ImplausibleMovement;
				weight = 1.0f + std::min(verdict.Amount / 256.0f, 3.0f);
				length = formatInto(details, "moved {}, {} px, {} px over the limit", (std::int32_t)(to.X - from.X),
					(std::int32_t)(to.Y - from.Y), (std::int32_t)verdict.Amount);
				break;
			case MovementViolation::ThroughWall:
				type = CheatViolation::PassedThroughWall;
				weight = 1.5f;
				length = formatInto(details, "to {}, {}, distance {} px", (std::int32_t)to.X, (std::int32_t)to.Y,
					(std::int32_t)verdict.Amount);
				break;
			case MovementViolation::InsideWall:
				type = CheatViolation::PassedThroughWall;
				weight = 1.0f;
				length = formatInto(details, "at {}, {}, inside for {} ms", (std::int32_t)to.X, (std::int32_t)to.Y,
					(std::int32_t)verdict.Amount);
				break;
			case MovementViolation::Flying:
				type = CheatViolation::Flying;
				weight = 0.5f;
				length = formatInto(details, "at {}, {}, not falling for {} ms", (std::int32_t)to.X, (std::int32_t)to.Y,
					(std::int32_t)verdict.Amount);
				break;
			case MovementViolation::Jump:
				type = CheatViolation::ShortTeleport;
				weight = 2.0f;
				length = formatInto(details, "moved {}, {} px at once", (std::int32_t)(to.X - from.X),
					(std::int32_t)(to.Y - from.Y));
				break;
			case MovementViolation::MovedFrozen:
				type = CheatViolation::MovedFrozen;
				weight = 2.0f;
				length = formatInto(details, "moved {} px", (std::int32_t)verdict.Amount);
				break;
		}
		if (verdict.IsAfterStall) {
			weight *= 0.5f;
		}
		ReportCheatViolation(peer, peerDesc, type, std::min(weight, maxWeight), { details, length });
	}

	const Scripting::PlayerMoves* MpLevelHandler::GetScriptPlayerMoves()
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts == nullptr) {
			return nullptr;
		}

		if (_scriptPlayerMovesRevision != _scripts->GetPlayerMovesRevision()) {
			_scriptPlayerMovesRevision = _scripts->GetPlayerMovesRevision();
			const Scripting::PlayerMoves& moves = _scripts->GetPlayerMoves();
			_scriptPlayerMoves = (moves.IsEmpty() ? nullptr : &moves);
			_scriptCallbackTiles.clear();
			std::size_t callbackCount = 0;
			for (const auto& source : moves.Sources) {
				if (source.CallbackId != Scripting::PlayerMoveSource::AnyTime) {
					callbackCount++;
				}
			}
			if (callbackCount > 0 && _eventMap != nullptr) {
				_eventMap->ForEachEvent([&](Events::EventMap::EventTile& event, std::int32_t x, std::int32_t y) {
					if (event.Event == EventType::AreaCallback) {
						for (const auto& source : moves.Sources) {
							if (source.CallbackId == std::int32_t(event.EventParams[0])) {
								_scriptCallbackTiles.push_back({ Vector2i(x, y), source.CallbackId });
							}
						}
					}
					return true;
				}, true);
			}
			if (_scriptPlayerMoves != nullptr && _isServer && !_isLocalSession &&
				_networkManager->GetServerConfiguration().AntiCheat != AntiCheatMode::Disabled) {
				std::size_t targetCount = 0;
				for (const auto& source : moves.Sources) {
					targetCount += source.Targets.size();
				}
				LOGI("[AC] Level script influences the movement of players (flags: 0x{:.2x}, places: {}, callbacks: {}, tiles with them: {})",
					(std::uint32_t)moves.AllFlags, targetCount, callbackCount, _scriptCallbackTiles.size());
			}
		}
		return _scriptPlayerMoves;
#else
		return nullptr;
#endif
	}

	void MpLevelHandler::TrackScriptCallbacks(AntiCheatState& antiCheat, Vector2f from, Vector2f to, std::uint64_t elapsedMs, std::uint64_t nowMs) const
	{
		constexpr float TileSize = (float)Tiles::TileSet::DefaultTileSize;
		constexpr std::uint64_t MaxElapsedMs = 10000;

		// The way isn't known, so any one that could be reached counts. A move longer than that isn't from the way to its end.
		float reach = AntiCheatCallbackDistance + GetMaxPlausibleSpeed() * FrameTimer::FramesPerSecond * std::min(elapsedMs, MaxElapsedMs) / 1000.0f;
		bool isReachable = ((to - from).SqrLength() <= reach * reach);
		for (const auto& tile : _scriptCallbackTiles) {
			auto isNear = [&](Vector2f pos, float distance) {
				Vector2f nearest = Vector2f(std::clamp(pos.X, tile.Pos.X * TileSize, (tile.Pos.X + 1) * TileSize),
					std::clamp(pos.Y, tile.Pos.Y * TileSize, (tile.Pos.Y + 1) * TileSize));
				return ((nearest - pos).SqrLength() <= distance * distance);
			};
			if (!isNear(from, reach) && (!isReachable || !isNear(to, AntiCheatCallbackDistance))) {
				continue;
			}
			bool found = false;
			for (auto& callback : antiCheat.ScriptCallbacks) {
				if (callback.CallbackId == tile.CallbackId) {
					callback.TouchedMs = nowMs;
					found = true;
					break;
				}
			}
			if (!found) {
				antiCheat.ScriptCallbacks.push_back({ tile.CallbackId, nowMs });
			}
		}
	}

	MpLevelHandler::ScriptMoveMatch MpLevelHandler::MatchScriptMove(const AntiCheatState& antiCheat, Vector2f from, Vector2f to, std::uint64_t elapsedMs, std::uint64_t nowMs) const
	{
#if defined(WITH_ANGELSCRIPT)
		using Scripting::PlayerMoveFlags;
		using TargetType = Scripting::PlayerMoveTarget::TargetType;
		constexpr float TileSize = (float)Tiles::TileSet::DefaultTileSize;

		if (_scriptPlayerMoves == nullptr) {
			return ScriptMoveMatch::None;
		}

		// The player could continue from the target in the meantime
		float distance = AntiCheatWarpTargetDistance + GetMaxPlausibleSpeed() * FrameTimer::FramesPerSecond * elapsedMs / 1000.0f;
		Vector2f diff = to - from;
		bool hasSameX = (std::abs(diff.X) <= distance);
		bool hasSameY = (std::abs(diff.Y) <= distance);

		// Moves that end at a known place, and the ones that depend on where the player was before
		struct KnownMove {
			Scripting::PlayerMoveTarget Target;
			ScriptMoveMatch Match;
		};
		SmallVector<KnownMove, 16> relativeMoves;
		SmallVector<std::pair<Vector2f, ScriptMoveMatch>, 16> starts;
		SmallVector<Vector2f, 16> warpTargets;
		starts.push_back({ from, ScriptMoveMatch::Triggered });

		ScriptMoveMatch result = ScriptMoveMatch::None;
		for (const auto& source : _scriptPlayerMoves->Sources) {
			ScriptMoveMatch known = ScriptMoveMatch::KnownPosition, any = ScriptMoveMatch::AnyPosition;
			if (source.CallbackId != Scripting::PlayerMoveSource::AnyTime) {
				bool isTouched = false;
				for (const auto& callback : antiCheat.ScriptCallbacks) {
					if (callback.CallbackId == source.CallbackId && nowMs - callback.TouchedMs <= AntiCheatCallbackMs) {
						isTouched = true;
						break;
					}
				}
				if (!isTouched) {
					continue;
				}
				known = any = ScriptMoveMatch::Triggered;
			}

			auto hasFlag = [&source](PlayerMoveFlags flag) {
				return ((source.Flags & flag) == flag);
			};
			if (hasFlag(PlayerMoveFlags::Carries) && antiCheat.CarriedMs != 0 && nowMs - antiCheat.CarriedMs <= AntiCheatCarriedMs) {
				return ScriptMoveMatch::Triggered;
			}

			// Each axis can be set separately
			bool matchesX = false, matchesY = false, matches = false;
			for (const auto& target : source.Targets) {
				switch (target.Type) {
					case TargetType::Tile:
						starts.push_back({ Vector2f(target.X * TileSize, target.Y * TileSize), known });
						break;
					case TargetType::Warp:
					case TargetType::AnyWarp:
						warpTargets.clear();
						_eventMap->GetWarpTargets(target.Type == TargetType::Warp ? std::int32_t(target.X) : -1, warpTargets);
						for (Vector2f pos : warpTargets) {
							starts.push_back({ pos, known });
						}
						break;
					default:
						relativeMoves.push_back({ target, known });
						break;
				}
				switch (target.Type) {
					case TargetType::Tile:
						matches |= ((to - Vector2f(target.X * TileSize, target.Y * TileSize)).SqrLength() <= distance * distance);
						break;
					case TargetType::Warp:
						matches |= _eventMap->IsNearWarpTarget(std::uint32_t(target.X), to, distance);
						break;
					case TargetType::AnyWarp:
						for (std::uint32_t id = 0; id <= UINT8_MAX && !matches; id++) {
							matches = _eventMap->IsNearWarpTarget(id, to, distance);
						}
						break;
					case TargetType::Offset: {
						// It could be done several times since the last update
						constexpr std::int32_t MaxRepeats = 8;
						for (std::int32_t i = 1; i <= MaxRepeats; i++) {
							matches |= ((diff - Vector2f(target.X, target.Y) * float(i)).SqrLength() <= distance * distance);
						}
						break;
					}
					case TargetType::PositionX:
						matchesX |= (std::abs(to.X - target.X) <= distance);
						break;
					case TargetType::PositionY:
						matchesY |= (std::abs(to.Y - target.Y) <= distance);
						break;
				}
			}
			if (matches || (matchesX && (matchesY || hasSameY)) || (matchesY && hasSameX)) {
				result = std::max(result, known);
			}

			bool hasAnyX = hasFlag(PlayerMoveFlags::AnyPositionX), hasAnyY = hasFlag(PlayerMoveFlags::AnyPositionY);
			if (hasFlag(PlayerMoveFlags::AnyPosition) || (hasAnyX && (hasAnyY || matchesY || hasSameY)) || (hasAnyY && (matchesX || hasSameX))) {
				result = std::max(result, any);
			}
		}
		if (result != ScriptMoveMatch::None) {
			return result;
		}

		// If an update gets lost, there can be several moves in the next one, for example a warp and a shift after it. It
		// happens rarely and only something that would be a violation gets here, but the number of combinations is limited.
		constexpr std::size_t MaxCombinations = 20000;
		std::size_t combinations = 0;
		auto apply = [](const Scripting::PlayerMoveTarget& target, Vector2f pos) {
			return (target.Type == TargetType::PositionX ? Vector2f(target.X, pos.Y)
				: (target.Type == TargetType::PositionY ? Vector2f(pos.X, target.Y) : pos + Vector2f(target.X, target.Y)));
		};
		for (const auto& [start, startMatch] : starts) {
			for (const auto& first : relativeMoves) {
				Vector2f pos = apply(first.Target, start);
				ScriptMoveMatch match = std::min(startMatch, first.Match);
				if ((to - pos).SqrLength() <= distance * distance) {
					result = std::max(result, match);
				}
				for (const auto& second : relativeMoves) {
					if ((to - apply(second.Target, pos)).SqrLength() <= distance * distance) {
						result = std::max(result, std::min(match, second.Match));
					}
				}
				combinations += relativeMoves.size() + 1;
				if (result == ScriptMoveMatch::Triggered || combinations > MaxCombinations) {
					return result;
				}
			}
		}
		return result;
#else
		return ScriptMoveMatch::None;
#endif
	}

	bool MpLevelHandler::ReviewUnexplainedMoves(const Peer& peer, PeerDescriptor& peerDesc, std::uint64_t nowMs, Vector2f& returnPos)
	{
		auto& moves = peerDesc.AntiCheat.UnexplainedMoves;
		if (moves.empty() || nowMs - moves[0].TimeMs < AntiCheatReviewMs) {
			return false;
		}

		// The server had enough time to make the same move, see SuspendPlayerUpdates()
		AntiCheatState::UnexplainedMove move = moves[0];
		moves.erase(moves.begin());
#if defined(WITH_ANGELSCRIPT)
		if (Scripting::PlayerScriptSandbox* sandbox = GetScriptSandbox(peerDesc, peerDesc.Player)) {
			bool isWall = (move.Verdict.Violation == MovementViolation::ThroughWall || move.Verdict.Violation == MovementViolation::InsideWall);
			float distance = AntiCheatWarpTargetDistance + GetMaxPlausibleSpeed() * FrameTimer::FramesPerSecond * move.Verdict.ElapsedMs / 1000.0f;
			float excess = (move.Verdict.Violation == MovementViolation::TooFast ? move.Verdict.Amount : -1.0f);
			if (sandbox->ExplainsMove(move.From, move.To, distance, excess, move.TimeMs) || (isWall && sandbox->ExplainsWalls(move.TimeMs))) {
				return false;
			}
			if (move.IsPossible) {
				// The sandbox doesn't have to be right. If it can't explain moves of more players again and again, most likely
				// it's wrong, but a single one can happen to anybody with a bad connection.
				std::size_t missCount = 0;
				bool isKnown = false;
				for (std::size_t i = 0; i < _scriptSandboxMisses.size(); ) {
					ScriptSandboxMiss& miss = _scriptSandboxMisses[i];
					if (nowMs > miss.LastMs + AntiCheatSandboxMissMs) {
						_scriptSandboxMisses.erase(&miss);
						continue;
					}
					if (miss.ClientID == peerDesc.ClientID) {
						miss.Count++;
						miss.LastMs = nowMs;
						isKnown = true;
					}
					if (miss.Count >= AntiCheatSandboxMissCount) {
						missCount++;
					}
					i++;
				}
				if (!isKnown) {
					_scriptSandboxMisses.push_back({ peerDesc.ClientID, 1, nowMs });
				}
				if (missCount >= 2 && missCount * 2 >= _players.size()) {
					LOGI("[AC] Level script moves players in a different way than expected, it won't be checked anymore");
					_isScriptSandboxTrusted = false;
					return false;
				}
				ReportMoveViolation(peer, peerDesc, move.Verdict, move.From, move.To, nowMs, AntiCheatScriptMoveWeight);
				if (_networkManager->GetServerConfiguration().AntiCheat != AntiCheatMode::Strict || !move.CanBeReturned ||
					!move.Verdict.IsRejected() || peerDesc.AntiCheat.Suspicion < AntiCheatNotifyThreshold) {
					// It may be a coincidence unless it happens again
					return false;
				}
				moves.clear();
				returnPos = move.From;
				return true;
			}
		} else if (move.IsPossible) {
			return false;
		}
#endif
		ReportMoveViolation(peer, peerDesc, move.Verdict, move.From, move.To, nowMs);
		if (!move.CanBeReturned || !move.Verdict.IsRejected()) {
			return false;
		}
		// The other ones followed after this one
		moves.clear();
		returnPos = move.From;
		return true;
	}

	Scripting::PlayerScriptSandbox* MpLevelHandler::GetScriptSandbox(const PeerDescriptor& peerDesc, Actors::Player* player)
	{
#if defined(WITH_ANGELSCRIPT)
		AntiCheatMode antiCheatMode = _networkManager->GetServerConfiguration().AntiCheat;
		if (antiCheatMode < AntiCheatMode::Balanced || !_isScriptSandboxTrusted || _scripts == nullptr || player == nullptr) {
			return nullptr;
		}
		const Scripting::PlayerMoves* scriptMoves = GetScriptPlayerMoves();
		if (scriptMoves == nullptr || !scriptMoves->CanBeRepeated || (scriptMoves->HasUnknownInputs && antiCheatMode != AntiCheatMode::Strict)) {
			return nullptr;
		}

		using Scripting::PlayerMoveFlags;
		constexpr PlayerMoveFlags PositionFlags = PlayerMoveFlags::AnyPosition | PlayerMoveFlags::AnyPositionX | PlayerMoveFlags::AnyPositionY;
		bool isNeeded = false;
		for (const auto& source : scriptMoves->Sources) {
			if (source.CallbackId == Scripting::PlayerMoveSource::AnyTime) {
				isNeeded |= (!source.Targets.empty() || (source.Flags & PositionFlags) != PlayerMoveFlags::None ||
					(antiCheatMode == AntiCheatMode::Strict && (source.Flags & PlayerMoveFlags::Walls) == PlayerMoveFlags::Walls));
			}
		}
		if (!isNeeded) {
			return nullptr;
		}
		Scripting::PlayerScriptSandbox* sandbox = _scripts->GetPlayerSandbox(player, peerDesc.ClientID);
		if (sandbox != nullptr && !sandbox->HasTriggers()) {
			std::uint32_t triggers = 0;
			for (std::int32_t id = 0; id < Tiles::TileMap::TriggerCount; id++) {
				if (GetTriggerStateForPeer(peerDesc, (std::uint8_t)id, _tileMap->GetTrigger((std::uint8_t)id))) {
					triggers |= (1u << id);
				}
			}
			sandbox->SetTriggers(triggers);
		}
		return (sandbox != nullptr && sandbox->IsRunning() ? sandbox : nullptr);
#else
		return nullptr;
#endif
	}

	MovementContext MpLevelHandler::GetMovementContext(const Peer& peer, RemotePlayerOnServer* player)
	{
		constexpr float MinExternalForce = 1.0f;

		MovementContext context;
		context.TileMap = _tileMap.get();
		context.EventMap = _eventMap.get();
		// A pole launch or Lori's sidekick are faster outside Reforged, but only for one frame or a short fixed distance, which is
		// covered by what is allowed at once, so nothing can keep a higher speed than this one
		context.MaxSpeed = Actors::Player::LegacyVerticalSpeedLimit + 1.0f;
		context.WaterLevel = std::min(GetWaterLevel(), GetPlayerWaterLevel());
		context.RoundTripTimeMs = _networkManager->GetRoundTripTimeMs(peer);
		AntiCheatMode antiCheatMode = _networkManager->GetServerConfiguration().AntiCheat;
		context.UseSurroundings = (antiCheatMode >= AntiCheatMode::Balanced);
		context.IsStrict = (antiCheatMode == AntiCheatMode::Strict);
#if defined(WITH_ANGELSCRIPT)
		if (const Scripting::PlayerMoves* scriptMoves = GetScriptPlayerMoves()) {
			// What a callback event changed can last, so it applies for the rest of the level
			using Scripting::PlayerMoveFlags;
			PlayerMoveFlags flags = PlayerMoveFlags::None;
			Scripting::PlayerScriptSandbox* sandbox = (context.IsStrict ? GetScriptSandbox(*player->GetPeerDescriptor(), player) : nullptr);
			for (const auto& source : scriptMoves->Sources) {
				if (source.CallbackId == Scripting::PlayerMoveSource::AnyTime && sandbox != nullptr) {
					// Long moves are compared with what the script did, see ReviewUnexplainedMoves()
					flags |= (source.Flags & (PlayerMoveFlags::Speed | PlayerMoveFlags::Carries | PlayerMoveFlags::Water | PlayerMoveFlags::Events));
					if (sandbox->ExplainsWalls(GetAntiCheatTimeMs())) {
						flags |= (source.Flags & PlayerMoveFlags::Walls);
					}
					context.HasScriptedFall = true;
					continue;
				}
				bool canHappen = (source.CallbackId == Scripting::PlayerMoveSource::AnyTime);
				for (const auto& callback : player->GetPeerDescriptor()->AntiCheat.ScriptCallbacks) {
					canHappen |= (callback.CallbackId == source.CallbackId);
				}
				if (canHappen) {
					flags |= source.Flags;
				}
			}
			constexpr PlayerMoveFlags PositionFlags = PlayerMoveFlags::AnyPosition | PlayerMoveFlags::AnyPositionX |
				PlayerMoveFlags::AnyPositionY | PlayerMoveFlags::Carries;
			context.HasScriptedSpeed = ((flags & (PositionFlags | PlayerMoveFlags::Speed)) != PlayerMoveFlags::None);
			context.HasScriptedWalls = ((flags & (PositionFlags | PlayerMoveFlags::Walls)) != PlayerMoveFlags::None);
			context.HasScriptedFall |= (flags != PlayerMoveFlags::None);
		}
#endif

		bool isRiding = (player->_activeModifier != Actors::Player::Modifier::None || player->IsBird() || player->_flyCheatActive);
		context.IsBoosted = (isRiding || player->_currentSpecialMove == Actors::Player::SpecialMoveType::Sidekick || player->_inTubeTime > 0.0f ||
			player->_isAttachedToPole || player->_hPoleCarry || std::abs(player->_externalForce.X) > MinExternalForce ||
			std::abs(player->_externalForce.Y) > MinExternalForce);
		context.IsHeld = (isRiding || player->_suspendType != SuspendType::None || player->_carryingObject != nullptr || player->_inWater ||
			player->_levelExiting != Actors::Player::LevelExitingState::None);
		context.IsNoclip = (!player->GetState(Actors::ActorState::CollideWithTileset) || player->_noclipCarryLeft > 0.0f);

		context.HasDirectionKey = (player->PressedKeys & ((1ull << (std::int32_t)PlayerAction::Left) | (1ull << (std::int32_t)PlayerAction::Right))) != 0;

		// The client gets to know about it later and is ahead when it ends, and if it holds the key that thaws it sooner,
		// it isn't known when exactly it did
		auto& antiCheat = player->GetPeerDescriptor()->AntiCheat;
		context.IsFrozen = (player->_frozenTimeLeft > 0.0f && antiCheat.FrozenSinceMs != 0 &&
			(player->PressedKeys & (1ull << (std::int32_t)PlayerAction::Fire)) == 0 &&
			GetAntiCheatTimeMs() - antiCheat.FrozenSinceMs >= AntiCheatFrozenGraceMs + 2 * context.RoundTripTimeMs);

		context.HasObjectNear = [this, player](Vector2f pos) {
			constexpr float Distance = 80.0f;
			bool found = false;
			FindCollisionActorsByAABB(player, AABBf(pos.X - Distance, pos.Y - Distance, pos.X + Distance, pos.Y + Distance), [&](Actors::ActorBase* actor) {
				if (runtime_cast<Actors::Weapons::ShotBase>(actor) != nullptr || runtime_cast<Actors::Collectibles::CollectibleBase>(actor) != nullptr) {
					return true;
				}
				if (runtime_cast<Actors::Player>(actor) != nullptr) {
					// Players can only be stood on
					Vector2f diff = actor->GetPos() - pos;
					if (std::abs(diff.X) > 40.0f || diff.Y < 0.0f) {
						return true;
					}
				}
				found = true;
				return false;
			});
			return found;
		};
		return context;
	}

	void MpLevelHandler::NotifyConsoleAndAdmins(const Peer& exceptPeer, StringView message)
	{
		SendMessage(Peer{}, UI::MessageLevel::Warning, message);
		for (auto& [otherPeer, otherPeerDesc] : _networkManager->GetPeers()) {
			if (otherPeerDesc->IsAdmin() && otherPeerDesc->RemotePeer && otherPeerDesc->RemotePeer != exceptPeer) {
				SendMessage(otherPeerDesc->RemotePeer, UI::MessageLevel::Warning, message);
			}
		}
	}

	bool MpLevelHandler::TrackUpdateArrival(AntiCheatState& antiCheat, std::uint64_t arrivedMs)
	{
		std::uint64_t elapsedMs = (antiCheat.UpdateArrivedMs != 0 && arrivedMs > antiCheat.UpdateArrivedMs ? arrivedMs - antiCheat.UpdateArrivedMs : 0);
		bool isAfterGap = (elapsedMs >= AntiCheatGapMs);
		if (isAfterGap) {
			antiCheat.GapEndMs = arrivedMs;
			antiCheat.GapLengthMs = elapsedMs;
			// Everything held up by the connection arrives at once, so the keys have to be from the middle of the gap
			if (antiCheat.KeysInGapMs != 0 && arrivedMs < antiCheat.KeysInGapMs + AntiCheatKeysInGapMs) {
				antiCheat.KeysInGapMs = 0;
			}
		} else if (antiCheat.GapLengthMs == 0) {
			antiCheat.KeysInGapMs = 0;
		}
		antiCheat.UpdateArrivedMs = std::max(antiCheat.UpdateArrivedMs, arrivedMs);
		return isAfterGap;
	}

	void MpLevelHandler::CheckConnectionGaps(const Peer& peer, PeerDescriptor& peerDesc, Vector2f pos, std::uint64_t nowMs)
	{
		auto& antiCheat = peerDesc.AntiCheat;
		if (antiCheat.GapLengthMs == 0 || nowMs < antiCheat.GapEndMs + AntiCheatGapEvaluateMs) {
			// The updates from the gap may be still coming one after another
			return;
		}

		std::uint64_t gapLengthMs = antiCheat.GapLengthMs;
		bool isWithheld = (antiCheat.KeysInGapMs != 0);
		antiCheat.GapLengthMs = 0;
		antiCheat.KeysInGapMs = 0;

		float distance = (pos - antiCheat.GapStartPos).Length();
		if (distance < AntiCheatGapMinDistance) {
			return;
		}

		if (isWithheld) {
			// Both are sent by the same thread and through the same channel, so an unmodified client always sends both
			char details[64];
			std::size_t length = formatInto(details, "moved {} px in {} ms, but sent only keys", (std::int32_t)distance, gapLengthMs);
			ReportCheatViolation(peer, peerDesc, CheatViolation::WithheldUpdates, 2.0f, { details, length });
			return;
		}

		std::uint32_t rttMs = _networkManager->GetRoundTripTimeMs(peer);
		if (rttMs >= AntiCheatGapMaxRttMs) {
			return;
		}
		for (auto& [otherPeer, otherPeerDesc] : _networkManager->GetPeers()) {
			if (otherPeerDesc.get() != &peerDesc && otherPeerDesc->AntiCheat.GapEndMs != 0) {
				std::int64_t diffMs = (std::int64_t)otherPeerDesc->AntiCheat.GapEndMs - (std::int64_t)antiCheat.GapEndMs;
				if (diffMs > -(std::int64_t)AntiCheatGapMs && diffMs < (std::int64_t)AntiCheatGapMs) {
					// More players at once, so it's rather the server or its connection
					return;
				}
			}
		}

		if (antiCheat.GapCount == 0 || nowMs - antiCheat.GapWindowStartMs > AntiCheatGapWindowMs) {
			antiCheat.GapWindowStartMs = nowMs;
			antiCheat.GapCount = 0;
		}
		antiCheat.GapCount++;
		if (antiCheat.GapCount < AntiCheatGapNotifyCount) {
			return;
		}

		// It can't be told apart from a bad connection, so it never adds to the suspicion, only a human can judge it
		LOGW("[AC] Player {} \"{}\" [{}] keeps moving in connection dropouts, {} in {} s, ping {} ms (not counted)", peerDesc.Player->_playerIndex,
			peerDesc.PlayerName, peer, antiCheat.GapCount, (nowMs - antiCheat.GapWindowStartMs) / 1000, rttMs);
		char message[256];
		std::size_t length = formatInto(message, "\f[c:#d0705d]{}\f[/c] has a bad connection or uses a lag switch ({} dropouts in {} s, ping {} ms)",
			peerDesc.PlayerName, antiCheat.GapCount, (nowMs - antiCheat.GapWindowStartMs) / 1000, rttMs);
		NotifyConsoleAndAdmins(peer, { message, length });
		antiCheat.GapCount = 0;
	}

	void MpLevelHandler::SendPlayerRespawn(PeerDescriptor& peerDesc, Vector2f pos, bool reloadsLevel)
	{
		if (peerDesc.Player->_playerType == PlayerType::Spectate) {
			// Its client can't do it, so it would never acknowledge it
			return;
		}
		// The client would drag its player back into the limited view
		RestoreCameraLimit(peerDesc.Player);
		SuspendPlayerUpdates(peerDesc, pos);
		static_cast<PlayerOnServer*>(peerDesc.Player)->_canTakeDamage = false;

		MemoryStream packet(13);
		packet.WriteVariableUint32(peerDesc.Player->_playerIndex);
		packet.WriteValueAsLE<std::int32_t>((std::int32_t)(pos.X * 512.0f));
		packet.WriteValueAsLE<std::int32_t>((std::int32_t)(pos.Y * 512.0f));
		packet.WriteValue<std::uint8_t>(reloadsLevel ? 1 : 0);
		_networkManager->SendTo(peerDesc.RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerRespawn, packet);
	}

	void MpLevelHandler::SuspendPlayerUpdates(PeerDescriptor& peerDesc, Vector2f pos, bool isCorrection)
	{
		peerDesc.LastUpdated = UINT64_MAX;
		peerDesc.AntiCheat.SuspendedPos = pos;
		peerDesc.AntiCheat.SuspendedMs = GetAntiCheatTimeMs();
		peerDesc.AntiCheat.GapLengthMs = 0;
		if (isCorrection) {
			return;
		}

		// If the server moves the player to the same place, the client only did it sooner
		auto& moves = peerDesc.AntiCheat.UnexplainedMoves;
		for (std::size_t i = 0; i < moves.size(); ) {
			if ((moves[i].To - pos).SqrLength() <= AntiCheatReviewDistance * AntiCheatReviewDistance) {
				moves.erase(moves.begin() + i);
			} else {
				moves[i].CanBeReturned = false;
				i++;
			}
		}
	}

	void MpLevelHandler::SendPlayerMoveInstantly(const Peer& peer, MpPlayer* player, Vector2f pos, Vector2f speed)
	{
		MemoryStream packet(20);
		packet.WriteVariableUint32(player->_playerIndex);
		packet.WriteValueAsLE<std::int32_t>((std::int32_t)(pos.X * 512.0f));
		packet.WriteValueAsLE<std::int32_t>((std::int32_t)(pos.Y * 512.0f));
		packet.WriteValueAsLE<std::int16_t>((std::int16_t)(speed.X * 512.0f));
		packet.WriteValueAsLE<std::int16_t>((std::int16_t)(speed.Y * 512.0f));
		packet.WriteValueAsLE<std::int16_t>((std::int16_t)(player->_externalForce.X * 512.0f));
		packet.WriteValueAsLE<std::int16_t>((std::int16_t)(player->_externalForce.Y * 512.0f));
		_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerMoveInstantly, packet);
	}

	bool MpLevelHandler::IsPlausibleClientWarp(Vector2f from, Vector2f to, float distance, WarpFlags& flags)
	{
		if (_eventMap == nullptr) {
			return false;
		}

		// The warp origin may lie anywhere the client could have reached since the last accepted update, but it's
		// limited, so this stays a short scan of the event map around the position
		constexpr float TileSize = (float)Tiles::TileSet::DefaultTileSize;
		constexpr float MaxReach = 8192.0f;
		distance = std::clamp(distance, 0.0f, MaxReach - AntiCheatWarpOriginDistance);
		float reach = AntiCheatWarpOriginDistance + distance;

		Vector2i layoutSize = _eventMap->GetSize();
		std::int32_t tx1 = std::max<std::int32_t>((std::int32_t)((from.X - reach) / TileSize), 0);
		std::int32_t ty1 = std::max<std::int32_t>((std::int32_t)((from.Y - reach) / TileSize), 0);
		std::int32_t tx2 = std::min<std::int32_t>((std::int32_t)((from.X + reach) / TileSize), layoutSize.X - 1);
		std::int32_t ty2 = std::min<std::int32_t>((std::int32_t)((from.Y + reach) / TileSize), layoutSize.Y - 1);

		for (std::int32_t ty = ty1; ty <= ty2; ty++) {
			for (std::int32_t tx = tx1; tx <= tx2; tx++) {
				std::uint8_t* eventParams;
				if (_eventMap->GetEventByPosition(tx, ty, &eventParams) != EventType::WarpOrigin) {
					continue;
				}

				// Distance to the nearest point of the tile
				float nearestX = std::clamp(from.X, tx * TileSize, (tx + 1) * TileSize);
				float nearestY = std::clamp(from.Y, ty * TileSize, (ty + 1) * TileSize);
				float originDistance = (Vector2f(nearestX, nearestY) - from).Length();
				if (originDistance > reach) {
					continue;
				}

				// Only what is left after the way to the origin
				float distanceLeft = distance - std::max(originDistance - AntiCheatWarpOriginDistance, 0.0f);
				if (!_eventMap->IsNearWarpTarget(eventParams[0], to, AntiCheatWarpTargetDistance + distanceLeft)) {
					continue;
				}

				flags = WarpFlags::Default;
				if (eventParams[2] != 0) {
					flags |= WarpFlags::IncrementLaps;
				}
				return true;
			}
		}

		return false;
	}

	bool MpLevelHandler::IsPlayerAdmin(Actors::Player* player) const
	{
		if (player == nullptr) {
			// The local console always runs on the server itself
			return true;
		}

		if (auto* mpPlayer = runtime_cast<MpPlayer>(player)) {
			auto peerDesc = mpPlayer->GetPeerDescriptor();
			if (peerDesc != nullptr) {
				// A player that is not connected remotely is a local (host) player
				return (!peerDesc->RemotePeer.IsValid() || peerDesc->IsAdmin());
			}
		}

		return false;
	}

	void MpLevelHandler::BeforeActorDestroyed(Actors::ActorBase* actor)
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			_scripts->OnActorDestroyed(actor);
			_scripts->ForgetObjectDraws(actor);
			_scripts->ForgetBullet(actor);
		}
#endif
		if (_isServer) {
			if (auto* player = runtime_cast<PlayerOnServer>(actor)) {
				// Players that hit each other hold each other, so a removed one stays alive for as long as the other
				// remembers it. It mustn't be updated anymore then (two removed ones would release each other from
				// their own update and be destroyed in the middle of it), and it has nobody to remember itself.
				player->SetParent(nullptr);
				auto lastAttacker = Death::move(player->_lastAttacker);
				player->_lastAttacker = nullptr;
			}
		}
		if (!_isServer || _isLocalSession) {
			// Nothing is remoted in a local session, so there is nothing to unregister or announce
			return;
		}

		std::uint32_t actorId;
		{
			std::unique_lock lock(_lock);
			auto it = _remotingActors.find(actor);
			if (it == _remotingActors.end()) {
				return;
			}

			actorId = it->second.ActorID;
			_remotingActors.erase(it);
			_remoteActors.erase(actorId);
		}

		MemoryStream packet(4);
		packet.WriteVariableUint32(actorId);

		_networkManager->SendTo([this, actorId](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized && IsActorKnownByPeer(peer, actorId));
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::DestroyRemoteActor, packet);

		ForgetReplicatedActor(actorId);
	}

	void MpLevelHandler::ProcessEvents(float timeMult)
	{
		// Process events only by server
		if DEATH_LIKELY(_isServer) {
			LevelHandler::ProcessEvents(timeMult);
		}
	}

	void MpLevelHandler::PauseGame()
	{
		LevelHandler::PauseGame();

		BroadcastLocalPlayerIdle(true);
	}

	void MpLevelHandler::ResumeGame()
	{
		LevelHandler::ResumeGame();

		BroadcastLocalPlayerIdle(false);
	}

	void MpLevelHandler::ShowConsole()
	{
		LevelHandler::ShowConsole();

		BroadcastLocalPlayerIdle(true);
	}

	void MpLevelHandler::HideConsole()
	{
		LevelHandler::HideConsole();

		BroadcastLocalPlayerIdle(false);
	}

	void MpLevelHandler::HandlePlayerLevelChanging(Actors::Player* player, ExitType exitType)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(5);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValue<std::uint8_t>((std::uint8_t)exitType);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerWarpIn, packet);
			}
		}
	}

	bool MpLevelHandler::HandlePlayerPush(Actors::Player* player, float pushSpeedX)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				peerDesc->AntiCheat.Movement.GrantBoost(GetAntiCheatTimeMs());

				MemoryStream packet(8);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValueAsLE<std::int32_t>((std::int32_t)(pushSpeedX * 512.0f));
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerPush, packet);
			}
		}

		return true;
	}

	bool MpLevelHandler::HandlePlayerSpring(Actors::Player* player, Vector2f pos, Vector2f force, bool keepSpeedX, bool keepSpeedY)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				peerDesc->AntiCheat.Movement.GrantBoost(GetAntiCheatTimeMs());

				std::uint8_t flags = 0;
				if (keepSpeedX) {
					flags |= 0x01;
				}
				if (keepSpeedY) {
					flags |= 0x02;
				}

				MemoryStream packet(17);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValueAsLE<std::int32_t>((std::int32_t)(pos.X * 512.0f));
				packet.WriteValueAsLE<std::int32_t>((std::int32_t)(pos.Y * 512.0f));
				packet.WriteValueAsLE<std::int16_t>((std::int16_t)(force.X * 512.0f));
				packet.WriteValueAsLE<std::int16_t>((std::int16_t)(force.Y * 512.0f));
				packet.WriteValue<std::uint8_t>(flags);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerActivateSpring, packet);
			}
		}

		return true;
	}

	void MpLevelHandler::HandlePlayerBeforeWarp(Actors::Player* player, Vector2f pos, WarpFlags flags)
	{
		if DEATH_LIKELY(_isServer) {
			if ((flags & (WarpFlags::Fast | WarpFlags::SkipWarpIn)) != WarpFlags::Default) {
				// Nothing to do, sending PlayerMoveInstantly packet is enough
				return;
			}

			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(5);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValue<std::uint8_t>(0xFF);	// Only temporary, no level changing
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerWarpIn, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerSetModifier(Actors::Player* player, Actors::Player::Modifier modifier, const std::shared_ptr<Actors::ActorBase>& decor)
	{
		if DEATH_LIKELY(_isServer && !_isLocalSession) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			std::uint32_t actorId;
			{
				std::unique_lock lock(_lock);
				auto it = _remotingActors.find(decor.get());
				if (it != _remotingActors.end()) {
					actorId = it->second.ActorID;
				} else {
					actorId = UINT32_MAX;
				}
			}

			// The decoration is kept by the rider, so a peer that deferred or parked it would never see it
			if (actorId != UINT32_MAX) {
				RevealActorToAllPeers(decor.get(), actorId);
			}

			MemoryStream packet(15);
			packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Modifier);
			packet.WriteVariableUint32(mpPlayer->_playerIndex);
			packet.WriteValue<std::uint8_t>((std::uint8_t)modifier);
			packet.WriteVariableUint32(actorId);
			packet.WriteVariableUint32((std::uint32_t)std::max<float>(mpPlayer->_copterFramesLeft, 0.0f));

			// Not only to the owning client, which simulates the modifier - the lizard copter is a separate actor that
			// is destroyed right after it's mounted (see Player::SetModifier()), so every other peer has to attach its
			// copy to the rider before the destruction arrives, otherwise the copter vanishes for them. It's sent in
			// the same frame and on the same channel, so it always arrives first.
			_networkManager->SendTo([this, self = peerDesc->RemotePeer](const Peer& peer) {
				if (peer == self) {
					return true;
				}
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
		}
	}

	void MpLevelHandler::HandlePlayerSetFlyCheat(Actors::Player* player, bool active)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(6);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::FlyCheat);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValue<std::uint8_t>(active ? 1 : 0);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerSetGravityFlipped(Actors::Player* player, bool flipped)
	{
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(6);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::GravityFlipped);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValue<std::uint8_t>(flipped ? 1 : 0);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerFreeze(Actors::Player* player, float timeLeft)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				peerDesc->AntiCheat.FrozenSinceMs = (timeLeft > 0.0f ? GetAntiCheatTimeMs() : 0);
				peerDesc->AntiCheat.FrozenReported = false;

				MemoryStream packet(9);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Freeze);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteVariableInt32((std::int32_t)timeLeft);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerHold(Actors::Player* player, Vector2f pos, float time)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(17);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::HeldAt);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValueAsLE<std::int32_t>((std::int32_t)(pos.X * 512.0f));
				packet.WriteValueAsLE<std::int32_t>((std::int32_t)(pos.Y * 512.0f));
				packet.WriteVariableInt32((std::int32_t)time);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerSetInvulnerability(Actors::Player* player, float timeLeft, Actors::Player::InvulnerableType type)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(10);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Invulnerable);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteVariableInt32((std::int32_t)timeLeft);
				packet.WriteValue<std::uint8_t>((std::uint8_t)type);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerSetScore(Actors::Player* player, std::int32_t value)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(9);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Score);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteVariableInt32((std::int32_t)value);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerSetHealth(Actors::Player* player, std::int32_t count)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(9);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Health);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteVariableInt32((std::int32_t)count);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerSetLives(Actors::Player* player, std::int32_t count)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(9);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Lives);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteVariableInt32((std::int32_t)count);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerTakeDamage(Actors::Player* player, std::int32_t amount, float pushForce)
	{
		// TODO: Only called by PlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto& serverConfig = _networkManager->GetServerConfiguration();
			auto* mpPlayer = static_cast<PlayerOnServer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				if (pushForce != 0.0f) {
					peerDesc->AntiCheat.Movement.GrantBoost(GetAntiCheatTimeMs());
				}

				MemoryStream packet(10);
				packet.WriteVariableUint32(player->_playerIndex);
				packet.WriteVariableInt32(player->_health);
				packet.WriteValueAsLE<std::int16_t>((std::int16_t)(pushForce * 512.0f));
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerTakeDamage, packet);
			}

			if (_silentKill) {
				if (peerDesc->ModeCarried != 0) {
					ClearCarried(*peerDesc);
					SyncPlayerModeState(player);
				}
				return;
			}

			if (serverConfig.GameMode == MpGameMode::TreasureHunt || serverConfig.GameMode == MpGameMode::TeamTreasureHunt) {
				std::uint32_t treasureLost = std::min<std::uint32_t>(peerDesc->TreasureCollected, std::uint32_t(std::max<std::int32_t>(mpPlayer->_gemsLostOnHit, 0)));
				// If the player is dead, drop half of the collected treasure instead
				if (mpPlayer->_health <= 0 && treasureLost < peerDesc->TreasureCollected / 2) {
					treasureLost = peerDesc->TreasureCollected / 2;
				}
				if (treasureLost > 0) {
					peerDesc->TreasureCollected -= treasureLost;

					if (peerDesc->RemotePeer) {
						MemoryStream packet2(9);
						packet2.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::TreasureCollected);
						packet2.WriteVariableUint32(mpPlayer->_playerIndex);
						packet2.WriteVariableUint32(peerDesc->TreasureCollected);
						_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet2);
					}

					Vector2f pos = mpPlayer->_pos;
					for (std::uint32_t i = 0; i < treasureLost; i++) {
						float dir = (Random().NextBool() ? -1.0f : 1.0f);
						float force = Random().NextFloat(10.0f, 20.0f);
						Vector3f spawnPos = Vector3f(pos.X, pos.Y, MainPlaneZ);
						std::uint8_t spawnParams[Events::EventSpawner::SpawnParamsSize] = { 0, 0x04 };
						auto actor = _eventSpawner.SpawnEvent(EventType::Gem, spawnParams, Actors::ActorState::None, spawnPos.As<std::int32_t>());
						if (actor != nullptr) {
							actor->AddExternalForce(dir * force, force);
							AddActor(actor);
						}
					}
				}
			}

			if (_levelState == LevelState::Running && player->_health <= 0) {
				peerDesc->Deaths++;

				if (peerDesc->RemotePeer) {
					MemoryStream packet3(9);
					packet3.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Deaths);
					packet3.WriteVariableUint32(mpPlayer->_playerIndex);
					packet3.WriteVariableUint32(peerDesc->Deaths);
					_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet3);
				}

				if (auto* attacker = GetWeaponOwner(mpPlayer->_lastAttacker.get())) {
					auto attackerPeerDesc = attacker->GetPeerDescriptor();

					// Do not award a kill for a friendly-fire teamkill (or a self-kill in a team mode) - the roasted
					// message below is still shown so players see what happened
					bool isTeamKill = (attacker != mpPlayer && IsTeamGameMode(serverConfig.GameMode) && attackerPeerDesc->Team == peerDesc->Team);
					if (isTeamKill) {
						ApplyDeathPenalty(peerDesc->Team, serverConfig.FriendlyFireCostsTeamPoint, serverConfig.FriendlyFire);
					} else if (attacker == mpPlayer) {
						// A self-inflicted death
						ApplySelfDeathPenalty(mpPlayer);
					}
					if (!isTeamKill && attacker != mpPlayer && (_gameMode == nullptr || _gameMode->CountsAsKill(*this, mpPlayer, attacker))) {
						attackerPeerDesc->Kills++;
						if (IsTeamGameMode(serverConfig.GameMode) && attackerPeerDesc->Team < MaxTeamCount) {
							_teamKills[attackerPeerDesc->Team]++;
						}

						if (attackerPeerDesc->RemotePeer) {
							MemoryStream packet4(9);
							packet4.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Kills);
							packet4.WriteVariableUint32(attacker->_playerIndex);
							packet4.WriteVariableUint32(attackerPeerDesc->Kills);
							_networkManager->SendTo(attackerPeerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet4);
						}
					}

					if (_gameMode != nullptr) {
						_gameMode->OnPlayerKilled(*this, mpPlayer, attacker);
					}

					// TRANSLATORS: Message in the console in multiplayer when a player is killed by another player, first {} is victim name, second {} is attacker name, keep \f[...] formatting as it is
					_console->WriteLine(UI::MessageLevel::Info, _f("\f[c:#d0705d]{}\f[/c] was roasted by \f[c:#d0705d]{}\f[/c]",
						peerDesc->PlayerName, attackerPeerDesc->PlayerName));

					if (auto webhook = _networkManager->GetWebhook()) {
						webhook->OnPlayerRoasted(peerDesc->PlayerName, attackerPeerDesc->PlayerName);
					}

					if (_isLocalSession) {
						// The console line above is the whole kill feed in a local session
						return;
					}

					MemoryStream packet5(19 + peerDesc->PlayerName.size() + attackerPeerDesc->PlayerName.size());
					packet5.WriteValue<std::uint8_t>((std::uint8_t)PeerPropertyType::Roasted);
					packet5.WriteVariableUint64(peerDesc->ClientID);
					packet5.WriteValue<std::uint8_t>((std::uint8_t)peerDesc->PlayerName.size());
					packet5.Write(peerDesc->PlayerName.data(), (std::uint32_t)peerDesc->PlayerName.size());
					packet5.WriteVariableUint64(attackerPeerDesc->ClientID);
					packet5.WriteValue<std::uint8_t>((std::uint8_t)attackerPeerDesc->PlayerName.size());
					packet5.Write(attackerPeerDesc->PlayerName.data(), (std::uint32_t)attackerPeerDesc->PlayerName.size());

					_networkManager->SendTo([this](const Peer& peer) {
						auto peerDesc = _networkManager->GetPeerDescriptor(peer);
						return (peerDesc && peerDesc->IsAuthenticated);
					}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PeerSetProperty, packet5);
				} else {
					ApplySelfDeathPenalty(mpPlayer);
					if (_gameMode != nullptr) {
						_gameMode->OnPlayerKilled(*this, mpPlayer, nullptr);
					}

					// TRANSLATORS: Message in the console in multiplayer when a player is killed by an enemy or a hazard (not by another player), {} is player name, keep \f[...] formatting as it is
					_console->WriteLine(UI::MessageLevel::Info, _f("\f[c:#d0705d]{}\f[/c] was roasted by environment",
						peerDesc->PlayerName));

					if (auto webhook = _networkManager->GetWebhook()) {
						webhook->OnPlayerRoasted(peerDesc->PlayerName, {});
					}

					if (_isLocalSession) {
						// The console line above is the whole kill feed in a local session
						return;
					}

					MemoryStream packet6(19 + peerDesc->PlayerName.size());
					packet6.WriteValue<std::uint8_t>((std::uint8_t)PeerPropertyType::Roasted);
					packet6.WriteVariableUint64(peerDesc->ClientID);
					packet6.WriteValue<std::uint8_t>((std::uint8_t)peerDesc->PlayerName.size());
					packet6.Write(peerDesc->PlayerName.data(), (std::uint32_t)peerDesc->PlayerName.size());
					packet6.WriteVariableUint64(0);
					packet6.WriteValue<std::uint8_t>(0);

					_networkManager->SendTo([this](const Peer& peer) {
						auto peerDesc = _networkManager->GetPeerDescriptor(peer);
						return (peerDesc && peerDesc->IsAuthenticated);
					}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PeerSetProperty, packet6);
				}
			}
		}
	}

	void MpLevelHandler::HandlePlayerBumped(Actors::Player* player, float controlLossTime)
	{
		// TODO: Only called by PlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<PlayerOnServer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			// The owning client simulates its own physics, so resync the post-bump position and velocity;
			// reuses the existing PlayerMoveInstantly packet.
			if (peerDesc->RemotePeer) {
				peerDesc->AntiCheat.Movement.GrantBoost(GetAntiCheatTimeMs());

				MemoryStream packet(24);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValueAsLE<std::int32_t>((std::int32_t)(mpPlayer->_pos.X * 512.0f));
				packet.WriteValueAsLE<std::int32_t>((std::int32_t)(mpPlayer->_pos.Y * 512.0f));
				packet.WriteValueAsLE<std::int16_t>((std::int16_t)(mpPlayer->_speed.X * 512.0f));
				packet.WriteValueAsLE<std::int16_t>((std::int16_t)(mpPlayer->_speed.Y * 512.0f));
				packet.WriteValueAsLE<std::int16_t>((std::int16_t)(mpPlayer->_externalForce.X * 512.0f));
				packet.WriteValueAsLE<std::int16_t>((std::int16_t)(mpPlayer->_externalForce.Y * 512.0f));
				// Only a push has these two, the client holds the speed for as long as the server does
				packet.WriteValueAsLE<std::uint16_t>((std::uint16_t)(controlLossTime * 512.0f));
				packet.WriteValueAsLE<std::uint16_t>((std::uint16_t)(mpPlayer->_rfBlastLeft * 512.0f));
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerMoveInstantly, packet);
			}
		}
	}

	bool MpLevelHandler::IsPlayerStackingEnabled() const
	{
		// An explicit setting wins outright, in whatever mode. Left unset, the game mode decides, and only
		// Cooperation gets it: standing on a team-mate is a way of helping them reach somewhere, while in a mode
		// where the others are opponents it is a way of pinning them, which none of those modes is built around.
		//
		// Independent of Reforged - the two modes differ in what *jumping out from under* someone does (see
		// Player::HandleJump), not in whether the stack exists at all.
		//
		// A client reaches this with `PlayerStackingSet` already true: the server packs the **resolved** value
		// into the level-property flags, so the mode has been taken into account before it arrives and must not
		// be applied a second time. See the flag packing, which calls this rather than reading the field.
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.PlayerStackingSet) {
			return serverConfig.PlayerStacking;
		}
		// Nobody stands on a player the others pass through
		if (serverConfig.PlayerCollisionSet && !serverConfig.PlayerCollision) {
			return false;
		}
		return (serverConfig.GameMode == MpGameMode::Cooperation);
	}

	bool MpLevelHandler::IsMinimapAllowed() const
	{
		// An explicit setting wins outright, in whatever mode. Left unset, the game mode decides, see
		// ServerConfiguration::AllowMinimapSet. Only the server asks, a client shows whatever track was synced to it.
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.AllowMinimapSet) {
			return serverConfig.AllowMinimap;
		}
		return (serverConfig.GameMode == MpGameMode::Race || serverConfig.GameMode == MpGameMode::TeamRace ||
				serverConfig.GameMode == MpGameMode::Cooperation);
	}

	bool MpLevelHandler::IsExtendedViewAllowed() const
	{
		// An explicit setting wins, unset Cooperation keeps its story view; a client gets the resolved value as explicit
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.AllowExtendedViewSet) {
			return serverConfig.AllowExtendedView;
		}
		return (serverConfig.GameMode != MpGameMode::Cooperation);
	}

	bool MpLevelHandler::IsLedgeClimbEnabled(const Actors::Player* player) const
	{
		// The server decides whether it can be used at all, the player can only turn it off - a remote player by the
		// preference its client sent
		if (!_networkManager->GetServerConfiguration().AllowLedgeClimb) {
			return false;
		}
		if (auto* remotePlayer = runtime_cast<RemotePlayerOnServer>(const_cast<Actors::Player*>(player))) {
			return remotePlayer->GetPeerDescriptor()->EnableLedgeClimb;
		}
		return LevelHandler::IsLedgeClimbEnabled(player);
	}

	Actors::ActorBase* MpLevelHandler::FindPlayerToStandOn(Actors::Player* player, float timeMult)
	{
		// Minimum horizontal overlap required to count as "on top of" the other player (not brushing its side)
		constexpr float MinHorizontalOverlap = 4.0f;
		// How close the feet must be to the other player's head to count as standing/landing on it
		constexpr float StandThreshold = 6.0f;

		// Through the shared predicate rather than reading `PlayerStacking` again, so the game-mode restriction
		// cannot apply to the bump path and miss this one
		if (!IsPlayerStackingEnabled()) {
			return nullptr;
		}

		// Only grab onto another player while falling or already resting, never while moving up (jumping off), a flying or
		// swimming one would stick to it
		if (player->_speed.Y < -0.1f || player->CanMoveVertically()) {
			return nullptr;
		}

		const AABBf& self = player->AABBInner;
		float feet = self.B;
		float nextFeet = feet + player->_speed.Y * timeMult;
		// Locate the other player's head from its position plus OUR collision head-offset (players are the same
		// size), not its AABB top: a client's RemoteActor uses the sprite box (taller than the collision box),
		// which would report the head ~16px too high and leave us floating.
		float headOffset = self.T - player->_pos.Y;

		// Treat the other player as a one-way platform: stand on it if our feet are at (or about to cross) its head
		// this frame, with enough horizontal overlap that we're really on top of it (not just brushing its side).
		auto isStandingOn = [&](Actors::ActorBase* actor) -> bool {
			const AABBf& o = actor->AABBInner;
			if (self.R - o.L < MinHorizontalOverlap || o.R - self.L < MinHorizontalOverlap) {
				return false;
			}
			float top = actor->_pos.Y + headOffset;
			return (feet <= top + StandThreshold && nextFeet >= top - StandThreshold);
		};

		if (_isServer) {
			for (auto* other : _players) {
				if (other == player) {
					continue;
				}
				auto* mpOther = static_cast<MpPlayer*>(other);
				if (mpOther->GetPeerDescriptor()->IsSpectating != SpectateMode::None || other->_health <= 0) {
					continue;
				}
				if (isStandingOn(other)) {
					return other;
				}
			}
		} else {
			std::unique_lock lock(_lock);
			for (auto& [actorId, remoteActor] : _remoteActors) {
				if (_playerNames.find(actorId) == _playerNames.end() || remoteActor == nullptr) {
					continue;
				}
				if (isStandingOn(remoteActor.get())) {
					return remoteActor.get();
				}
			}
		}
		return nullptr;
	}

	void MpLevelHandler::HandlePlayerRefreshAmmo(Actors::Player* player, WeaponType weaponType)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(8);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::WeaponAmmo);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValue<std::uint8_t>((std::uint8_t)weaponType);
				packet.WriteValueAsLE<std::uint16_t>((std::uint16_t)mpPlayer->_inventory.WeaponAmmo[(std::uint8_t)weaponType]);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerRefreshWeaponUpgrades(Actors::Player* player, WeaponType weaponType)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(7);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::WeaponUpgrades);
				packet.WriteVariableUint32(player->_playerIndex);
				packet.WriteValue<std::uint8_t>((std::uint8_t)weaponType);
				packet.WriteValue<std::uint8_t>((std::uint8_t)player->_inventory.WeaponUpgrades[(std::uint8_t)weaponType]);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerMorphTo(Actors::Player* player, PlayerType type)
	{
		// TODO: Only called by PlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (!_isLocalSession) {
				String metadataPath = fs::FromNativeSeparators(mpPlayer->_metadata->Path);

				MemoryStream packet(9 + metadataPath.size());
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValue<std::uint8_t>(0); // Flags (Reserved)
				packet.WriteVariableUint32((std::uint32_t)metadataPath.size());
				packet.Write(metadataPath.data(), (std::uint32_t)metadataPath.size());
				_networkManager->SendTo([otherPeer = peerDesc->RemotePeer](const Peer& peer) {
					return (peer != otherPeer);
				}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::ChangeRemoteActorMetadata, packet);
			}

			if (peerDesc->RemotePeer) {
				MemoryStream packet2(6);
				packet2.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::PlayerType);
				packet2.WriteVariableUint32(mpPlayer->_playerIndex);
				packet2.WriteValue<std::uint8_t>((std::uint8_t)type);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet2);
			}
		}
	}

	void MpLevelHandler::HandlePlayerSetDizzy(Actors::Player* player, float timeLeft)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(9);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Dizzy);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteVariableInt32((std::int32_t)timeLeft);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerSetBeingStoodOn(Actors::Player* player, bool beingStoodOn)
	{
		// The owning client predicts its own player and can't see a remote player standing on it, so the server (which
		// simulates everyone) tells it when to show/hide the cosmetic lift animation. Other peers already see it via
		// the normal remoting-actor animation sync.
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(6);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::BeingStoodOn);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValue<std::uint8_t>(beingStoodOn ? 1 : 0);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerSetShield(Actors::Player* player, ShieldType shieldType, float timeLeft)
	{
		if DEATH_LIKELY(_isServer && !_isLocalSession) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);

			// Broadcast to every synchronized peer, not just the owning one: the owner applies it to its local
			// player while the other peers apply it to this player's RemoteActor, so they render the shield
			// decoration around the remote player too.
			MemoryStream packet(10);
			packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Shield);
			packet.WriteVariableUint32(mpPlayer->_playerIndex);
			packet.WriteValue<std::uint8_t>((std::uint8_t)shieldType);
			packet.WriteVariableInt32((std::int32_t)timeLeft);
			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
		}
	}

	void MpLevelHandler::SyncPlayerInventoryToPeer(Actors::Player* player)
	{
		if (!_isServer || _isLocalSession) {
			return;
		}

		auto* mpPlayer = static_cast<MpPlayer*>(player);
		auto peerDesc = mpPlayer->GetPeerDescriptor();
		if (peerDesc == nullptr || !peerDesc->RemotePeer) {
			return;
		}

		for (std::int32_t i = 0; i < (std::int32_t)WeaponType::Count; i++) {
			MemoryStream packet(8);
			packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::WeaponAmmo);
			packet.WriteVariableUint32(mpPlayer->_playerIndex);
			packet.WriteValue<std::uint8_t>((std::uint8_t)i);
			packet.WriteValueAsLE<std::uint16_t>(mpPlayer->_inventory.WeaponAmmo[i]);
			_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);

			MemoryStream packet2(7);
			packet2.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::WeaponUpgrades);
			packet2.WriteVariableUint32(mpPlayer->_playerIndex);
			packet2.WriteValue<std::uint8_t>((std::uint8_t)i);
			packet2.WriteValue<std::uint8_t>(mpPlayer->_inventory.WeaponUpgrades[i]);
			_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet2);
		}

		// The currently selected weapon isn't sent here on purpose - it's part of the carry-over the client applies in
		// Player::ReceiveLevelCarryOver(), and PlayerChangeWeapon is handled on the network thread, so it could
		// otherwise overtake the ammo updates queued above
	}

	void MpLevelHandler::HandlePlayerSetAmbientLight(Actors::Player* player, float value, bool applyNow, bool asCheckpoint)
	{
		if (!_isServer || _isLocalSession || player == nullptr) {
			return;
		}

		auto* mpPlayer = static_cast<MpPlayer*>(player);
		auto peerDesc = mpPlayer->GetPeerDescriptor();
		if (peerDesc == nullptr || !peerDesc->RemotePeer) {
			return;
		}

		std::uint8_t flags = 0;
		if (applyNow) {
			flags |= 0x01;
		}
		if (asCheckpoint) {
			flags |= 0x02;
		}
		if (flags == 0) {
			return;
		}

		// Sent as an exact float rather than a scaled integer, so the value the client applies is bit-identical to the
		// server's - which is what lets SetAmbientLight() above suppress redundant sends with a plain comparison
		MemoryStream packet(11);
		packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::AmbientLight);
		packet.WriteVariableUint32(mpPlayer->_playerIndex);
		packet.WriteValue<std::uint8_t>(flags);
		packet.WriteValueAsLE<float>(value);
		_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
	}

	void MpLevelHandler::HandlePlayerSetSugarRush(Actors::Player* player, float timeLeft)
	{
		if DEATH_LIKELY(_isServer && !_isLocalSession) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();
			if (peerDesc == nullptr) {
				return;
			}

			// The owning client drives its own white-mask renderer, star trail, music and prediction from this. Other
			// peers already see the white renderer, because the renderer type of every player is part of the periodic
			// actor update (see OnEndFrame), but the star trail is local debris they have to spawn themselves.
			MemoryStream packet(10);
			packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::SugarRush);
			packet.WriteVariableUint32(mpPlayer->_playerIndex);
			packet.WriteVariableInt32((std::int32_t)timeLeft);

			_networkManager->SendTo([this, self = peerDesc->RemotePeer](const Peer& peer) {
				if (peer == self) {
					return true;
				}
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
		}
	}

	void MpLevelHandler::HandlePlayerEmitWeaponFlare(Actors::Player* player)
	{
		// TODO: Only called by RemotePlayerOnServer
		if DEATH_LIKELY(_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(4);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerEmitWeaponFlare, packet);
			}
		}
	}

	void MpLevelHandler::HandlePlayerWeaponChanged(Actors::Player* player, Actors::Player::SetCurrentWeaponReason reason)
	{
		if (_isServer) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RemotePeer) {
				MemoryStream packet(6);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValue<std::uint8_t>((std::uint8_t)mpPlayer->_currentWeapon);
				packet.WriteValue<std::uint8_t>((std::uint8_t)reason);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerChangeWeapon, packet);
			}
		} else {
			auto* remotablePlayer = static_cast<Actors::Multiplayer::RemotablePlayer*>(player);
			if (!remotablePlayer->ChangingWeaponFromServer) {
				SendLocalPlayerState();
				MemoryStream packet(5);
				packet.WriteVariableUint32(_lastSpawnedActorId);
				packet.WriteValue<std::uint8_t>((std::uint8_t)player->_currentWeapon);
				_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::PlayerChangeWeaponRequest, packet);
			}
		}
	}

	void MpLevelHandler::InitializeRequiredAssets()
	{
		_requiredAssets.clear();

		// Each one only once, clients answer for every item and a repeated answer is refused
		auto isListed = [this](AssetType type, StringView path) {
			for (const auto& asset : _requiredAssets) {
				if (asset.Type == type && asset.Path == path) {
					return true;
				}
			}
			return false;
		};

		auto levelFullPath = GetAssetFullPath(AssetType::Level, _levelName);
		auto s = (!levelFullPath.empty() ? fs::Open(levelFullPath, FileAccess::Read) : nullptr);
		if (s != nullptr && s->IsValid()) {
			_requiredAssets.emplace_back(AssetType::Level, _levelName, levelFullPath, s->GetSize(), nCine::crc32(*s));
		}

		// Those added by the script are offered below, under the names the script knows them by
		auto usedTileSetPaths = _tileMap->GetUsedTileSetPaths(true);
		for (const auto& tileSetPath : usedTileSetPaths) {
			if (isListed(AssetType::TileSet, tileSetPath)) {
				// A level can use a tile set more times, such as with other palettes
				continue;
			}
			auto tileSetFullPath = GetAssetFullPath(AssetType::TileSet, tileSetPath);
			auto s = (!tileSetFullPath.empty() ? fs::Open(tileSetFullPath, FileAccess::Read) : nullptr);
			if (s != nullptr && s->IsValid()) {
				_requiredAssets.emplace_back(AssetType::TileSet, tileSetPath, tileSetFullPath, s->GetSize(), nCine::crc32(*s));
			}
		}

		if (!_musicDefaultPath.empty()) {
			auto musicFullPath = GetAssetFullPath(AssetType::Music, _musicDefaultPath);
			auto s = (!musicFullPath.empty() ? fs::Open(musicFullPath, FileAccess::Read) : nullptr);
			if (s != nullptr && s->IsValid()) {
				_requiredAssets.emplace_back(AssetType::Music, _musicDefaultPath, musicFullPath, s->GetSize(), nCine::crc32(*s));
			}
		}

#if defined(WITH_ANGELSCRIPT)
		// The script of the level and what it includes or requires (`#pragma require`), the clients run the same one
		if (_scripts != nullptr && !_scripts->IsScriptTextOverridden()) {
			auto addAsset = [this, &isListed](AssetType type, StringView path, StringView fullPath, bool optional) {
				if (isListed(type, path)) {
					return;
				}
				auto s = (!fullPath.empty() ? fs::Open(fullPath, FileAccess::Read) : nullptr);
				if (s != nullptr && s->IsValid()) {
					_requiredAssets.emplace_back(type, path, fullPath, s->GetSize(), nCine::crc32(*s));
				} else if (!optional) {
					LOGW("File \"{}\" required by the level script was not found", path);
				}
			};

			if (!_scripts->GetScriptPath().empty()) {
				addAsset(AssetType::Script, String(_levelName + ".j2as"_s), _scripts->GetScriptPath(), false);
			}
			for (std::int32_t i = 1; i < _scripts->GetModuleCount(); i++) {
				if (!_scripts->IsModuleLoaded(i)) {
					// The clients don't run it either
					continue;
				}
				const Scripting::ScriptMutator& mutator = _scripts->GetMutator(i);
				addAsset(AssetType::Script, MutatorCatalog::GetAssetPath(mutator.Name, mutator.Name), mutator.Path, false);
			}
			// What `jjMusicLoad()` plays is offered as music
			static constexpr StringView MusicExtensions[] = { "j2b"_s, "it"_s, "s3m"_s, "xm"_s, "mod"_s, "mo3"_s, "mptm"_s, "umx"_s, "mp3"_s, "ogg"_s };
			for (const auto& file : _scripts->GetRequiredFiles()) {
				if (!_scripts->IsModuleLoaded(file.ModuleIndex)) {
					continue;
				}
				String extension = fs::GetExtension(file.Name);
				bool isMusic = false;
				for (StringView musicExtension : MusicExtensions) {
					isMusic |= (extension == musicExtension);
				}
				if (extension == "j2t"_s) {
					String tileSetPath = StringUtils::lowercase(file.Name.exceptSuffix(extension.size() + 1));
					String storedPath;
#	if defined(WITH_LEVEL_PACKS)
					// A tile set of a pack is offered under its original name, unless the level uses it itself
					auto& library = LevelPacks::LevelPackLibrary::Get();
					if (file.ModuleIndex > 0 && !_scripts->GetMutator(file.ModuleIndex).PackPath.empty()) {
						storedPath = library.FindTileSet(_scripts->GetMutator(file.ModuleIndex).PackPath, tileSetPath);
					}
					if (storedPath.empty()) {
						storedPath = library.FindTileSet(_levelName, tileSetPath);
					}
					if (!storedPath.empty() && isListed(AssetType::TileSet, storedPath)) {
						continue;
					}
#	endif
					addAsset(AssetType::TileSet, tileSetPath, GetAssetFullPath(AssetType::TileSet, !storedPath.empty() ? storedPath : tileSetPath), file.Optional);
				} else if (isMusic) {
					String fullPath = ContentResolver::Get().FindMusic(file.Name, _levelName);
					addAsset(AssetType::Music, file.Name, !fullPath.empty() ? fullPath : file.FullPath, file.Optional);
				} else {
					addAsset(AssetType::Script, file.ModuleIndex > 0 ? MutatorCatalog::GetAssetPath(_scripts->GetMutator(file.ModuleIndex).Name, file.Name)
						: GetScriptAssetPath(_levelName, file.Name), file.FullPath, file.Optional);
				}
			}
			// Tile sets the script added without requiring them
			for (StringView tileSetPath : _tileMap->GetUsedTileSetPaths()) {
				String originalPath = Scripting::GetOriginalFileName(tileSetPath);
				if (!isListed(AssetType::TileSet, tileSetPath)) {
					addAsset(AssetType::TileSet, originalPath, GetAssetFullPath(AssetType::TileSet, tileSetPath), true);
				}
			}
		}
#endif
	}

	void MpLevelHandler::SyncPlayerSpriteModes()
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts == nullptr) {
			return;
		}
		for (auto* player : _players) {
			auto* mpPlayer = static_cast<PlayerOnServer*>(player);
			std::int32_t spriteMode = _scripts->GetPlayerSpriteMode(player);
			if (mpPlayer->_spriteModeLastSent == spriteMode) {
				continue;
			}
			mpPlayer->_spriteModeLastSent = spriteMode;

			MemoryStream packet(10);
			packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::SpriteMode);
			packet.WriteVariableUint32(player->_playerIndex);
			packet.WriteVariableInt32(spriteMode);
			_networkManager->SendTo([this, self = mpPlayer->GetPeerDescriptor()->RemotePeer](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peer != self && peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
		}
#endif
	}

	void MpLevelHandler::SendActorUpdates(float timeMult)
	{
		SyncPlayerSpriteModes();

		struct ActorSnapshot {
			Actors::ActorBase* Actor;
			std::uint32_t ActorID;
			Vector2f Pos;
			std::int32_t PosX;
			std::int32_t PosY;
			std::int32_t ShownPosX;		// What spectators get, only for players
			std::int32_t ShownPosY;
			std::uint32_t Animation;
			std::uint16_t Rotation;
			std::uint16_t ScaleX;
			std::uint16_t ScaleY;
			std::uint8_t RendererType;
			std::uint8_t Alpha;
			std::uint8_t AnimStarts;
			std::uint32_t AnimFrame;
			std::uint32_t AnimDuration;	// In milliseconds, 0 if it's the one of the metadata
			std::uint8_t Flags;
			bool IsTransition;
			bool IsPlayer;
			bool JustWarped;
			bool AlwaysShown;
			bool HasDraws;
			std::uint32_t LightsOffset;
			std::uint32_t LightsSize;
			std::uint32_t LightsHash;
			std::uint32_t DrawsOffset;
			std::uint32_t DrawsSize;
			std::uint32_t DrawsHash;
		};

		SmallVector<ReplicationPeer, 8> peers;
		CollectReplicationPeers(peers);
		SmallVector<Vector2f, 16> playerPositions;
		CollectPlayerPositions(playerPositions);
		std::int64_t now = StateInterpolationBuffer::Now();

		// A peer that asks too often waits for it, a full update is large
		constexpr std::uint32_t MinResyncInterval = (std::uint32_t)(UpdatesPerSecond / 2.0f);
		SmallVector<Peer, 0> resyncPeers = Death::move(_forceResyncPeers);
		_forceResyncPeers.clear();

		// Everything is sampled once, only what each peer is sent differs
		SmallVector<ActorSnapshot, 0> snapshots;
		SmallVector<std::uint8_t, 0> lightBlocks;
		MemoryStream drawBlocks;
		SmallVector<LightEmitter, MaxRemotedLights> lights;
		SmallVector<std::uint8_t, MaxRemotedLightsSize> lightBlock;

		auto computeHash = [](const std::uint8_t* bytes, std::uint32_t size) {
			std::uint32_t hash = 2166136261u;
			for (std::uint32_t i = 0; i < size; i++) {
				hash = (hash ^ bytes[i]) * 16777619u;
			}
			return hash;
		};

		auto addSnapshot = [&](Actors::ActorBase* actor, std::uint32_t actorId, bool isPlayer) -> ActorSnapshot& {
			auto& s = snapshots.emplace_back();
			s.Actor = actor;
			s.ActorID = actorId;
			s.Pos = actor->_pos;
			s.PosX = (std::int32_t)(actor->_pos.X * 512.0f);
			s.PosY = (std::int32_t)(actor->_pos.Y * 512.0f);
			s.ShownPosX = s.PosX;
			s.ShownPosY = s.PosY;
			const auto* graphics = (actor->_currentTransition != nullptr ? actor->_currentTransition : actor->_currentAnimation);
			s.Animation = (std::uint32_t)(graphics != nullptr ? graphics->State : AnimState::Idle);
			s.IsTransition = (actor->_currentTransition != nullptr);
			s.AnimStarts = actor->_renderer.AnimStarts;
			s.AnimFrame = (graphics != nullptr ? (std::uint32_t)std::max<std::int32_t>(actor->_renderer.CurrentFrame - graphics->FrameOffset, 0) : 0);
			s.AnimDuration = 0;
			if (graphics != nullptr && !actor->_renderer.AnimPaused && actor->_renderer.AnimDuration > 0.0f && actor->_renderer.AnimDuration != graphics->AnimDuration) {
				s.AnimDuration = (std::uint32_t)std::clamp<float>(actor->_renderer.AnimDuration * 1000.0f + 0.5f, 1.0f, float(Actors::Multiplayer::RemotedAnimation::MaxDurationMs));
			}

			float rotation = actor->_renderer.GetRotation();
			if (rotation < 0.0f) rotation += fRadAngle360;
			s.Rotation = (std::uint16_t)(rotation * UINT16_MAX / fRadAngle360);
			Vector2f scale = actor->_renderer.GetScale();
			s.ScaleX = (std::uint16_t)Half{scale.X};
			s.ScaleY = (std::uint16_t)Half{scale.Y};
			Actors::ActorRendererType rendererType = actor->_renderer.GetRendererType();
			if (isPlayer && rendererType == Actors::ActorRendererType::Outline) {
				// Outline renderer type is local-only
				rendererType = Actors::ActorRendererType::Default;
			}
			s.RendererType = (std::uint8_t)rendererType;
			s.Alpha = UINT8_MAX;
			if (rendererType != Actors::ActorRendererType::FrozenMask && actor->_renderer.GetRendererType() != Actors::ActorRendererType::Outline) {
				// These two use it for their own transition
				s.Alpha = (std::uint8_t)(std::clamp(actor->_renderer.GetColor().A, 0.0f, 1.0f) * 255.0f + 0.5f);
			}

			s.Flags = 0;
			bool isShown = (isPlayer ? actor->_renderer.IsDrawEnabled() : IsActorShownToClients(actor));
#if defined(WITH_ANGELSCRIPT)
			if (isPlayer && _scripts != nullptr && _scripts->IsPlayerInvisible(static_cast<Actors::Player*>(actor))) {
				isShown = false;
			}
#endif
			if (isShown) {
				s.Flags |= 0x04;
			}
			if (actor->_renderer.AnimPaused) {
				s.Flags |= 0x08;
			}
			if (actor->_renderer.IsFlippedX()) {
				s.Flags |= 0x10;
			}
			if (actor->_renderer.IsFlippedY()) {
				s.Flags |= 0x20;
			}
			s.IsPlayer = isPlayer;
			s.JustWarped = false;
			s.AlwaysShown = false;

			lights.clear();
			actor->EmitRemotedLights(lights);
			EncodeRemotedLights(lightBlock, actor->_pos, lights, HasScriptLightSwarm(actor));
			s.LightsOffset = (std::uint32_t)lightBlocks.size();
			s.LightsSize = (std::uint32_t)lightBlock.size();
			s.LightsHash = computeHash(lightBlock.data(), s.LightsSize);
			lightBlocks.append(lightBlock.begin(), lightBlock.end());

			// What the scripts drew for the object in its last tick, the clients draw it by their own copy of it
			s.HasDraws = false;
			s.DrawsOffset = s.DrawsSize = s.DrawsHash = 0;
#if defined(WITH_ANGELSCRIPT)
			if (!isPlayer && _scripts != nullptr && _scripts->HasObjectDraws(actor)) {
				std::uint32_t offset = (std::uint32_t)drawBlocks.GetSize();
				_scripts->WriteObjectDraws(actor, drawBlocks);
				s.HasDraws = true;
				s.DrawsOffset = offset;
				s.DrawsSize = (std::uint32_t)drawBlocks.GetSize() - offset;
				s.DrawsHash = computeHash(drawBlocks.GetBuffer() + offset, s.DrawsSize);
			}
#endif
			return s;
		};

		bool playersShown = (IsMinimapAllowed() && !_orderedRaceCheckpoints.empty());
#if defined(WITH_ANGELSCRIPT)
		// A script of JJ2+ knows where everybody is
		playersShown |= (_scripts != nullptr && (_scripts->GetPlayerMoves().LocalState & Scripting::PlayerStateFlags::Others) != Scripting::PlayerStateFlags::None);
#endif
		for (Actors::Player* player : _players) {
			auto* mpPlayer = static_cast<PlayerOnServer*>(player);
			// Skip spectate players - don't send their position to other clients
			if (mpPlayer->_playerType == PlayerType::Spectate) {
				continue;
			}

			auto& s = addSnapshot(player, (std::uint32_t)player->_playerIndex, true);
			s.JustWarped = mpPlayer->_justWarped;
			mpPlayer->_justWarped = false;
			if (auto* remotePlayer = runtime_cast<RemotePlayerOnServer>(mpPlayer)) {
				// Between two reports, the position is only a guess. The view of a spectator follows the player, so all of it
				// would shake with that, and a longer delay doesn't matter to a spectator
				if (s.JustWarped) {
					remotePlayer->ResetDisplayPos();
				} else if (remotePlayer->GetHealth() > 0) {
					Vector2f shownPos = remotePlayer->GetDisplayPosAt(now);
					s.ShownPosX = (std::int32_t)(shownPos.X * 512.0f);
					s.ShownPosY = (std::int32_t)(shownPos.Y * 512.0f);
				}
			}
			// The HUD points to who is wanted by the mode, wherever it is
			constexpr std::uint8_t WantedFlags = (std::uint8_t)GameModes::PlayerModeFlags::It | (std::uint8_t)GameModes::PlayerModeFlags::CarriesFlag;
			s.AlwaysShown = (playersShown || (mpPlayer->GetPeerDescriptor()->ModeFlags & WantedFlags) != 0);
			for (const auto& flag : _ctfFlags) {
				if (flag.State == CtfFlagState::Carried && flag.CarrierPlayerIndex == s.ActorID) {
					s.AlwaysShown = true;
				}
			}
		}

		{
			std::unique_lock lock(_lock);
			for (const auto& [remotingActor, remotingActorInfo] : _remotingActors) {
				// A mirrored actor is recreated from its real class on the client, which applies no updates and runs its script itself
				if (!remotingActorInfo.IsMirrored) {
					addSnapshot(remotingActor, remotingActorInfo.ActorID, false);
				}
			}
		}

		constexpr std::int32_t ParkedPosX = (std::int32_t)(ParkedActorPos * 512.0f);
		constexpr std::int32_t ParkedPosY = (std::int32_t)(ParkedActorPos * 512.0f);

		std::int64_t totalSize = 0, totalCompressedSize = 0;

		for (const auto& rp : peers) {
			auto& replication = _peerReplication[rp.RemotePeer];
			replication.LastUpdated = _lastUpdated;

			bool resync = _forceResyncPending;
			if (!resync && std::find(resyncPeers.begin(), resyncPeers.end(), rp.RemotePeer) != resyncPeers.end()) {
				resync = (replication.LastResync == 0 || _lastUpdated - replication.LastResync >= MinResyncInterval);
				if (!resync) {
					_forceResyncPeers.push_back(rp.RemotePeer);
				}
			}
			if (resync) {
				replication.LastResync = _lastUpdated;
			}

			MemoryStream body(64 + snapshots.size() * 12);
			std::uint32_t actorCount = 0;
			MemoryStream drawsBody(drawBlocks.GetSize() == 0 ? 0 : 64 + drawBlocks.GetSize());
			std::uint32_t drawsCount = 0;
			auto appendDraws = [&](const ActorSnapshot& s, ReplicatedActorState& state) {
				// Again now and then, an update may get lost
				constexpr std::uint32_t DrawsRefreshInterval = 30;
				bool refresh = (((_lastUpdated + s.ActorID) % DrawsRefreshInterval) == 0);
				if (resync || !state.DrawsSent || state.LastDrawsHash != s.DrawsHash || refresh) {
					drawsBody.WriteVariableUint32(s.ActorID);
					drawsBody.WriteVariableUint32(s.DrawsSize);
					drawsBody.Write(drawBlocks.GetBuffer() + s.DrawsOffset, s.DrawsSize);
					drawsCount++;
					state.DrawsSent = true;
					state.LastDrawsHash = s.DrawsHash;
				}
			};

			for (const auto& s : snapshots) {
				// The own player is simulated by the client itself
				if (s.Actor == rp.Player) {
					continue;
				}

				auto& state = replication.Actors[s.ActorID];
				bool isRelevant, isFar = false;
				if (s.IsPlayer) {
					// A spectator can cut to any player at any time
					isRelevant = (rp.Player != nullptr && (rp.IsSpectating || IsWithinRelevance(rp.Player->_pos, s.Pos, state.IsRelevant)));
					if (!isRelevant && rp.Player != nullptr && s.AlwaysShown) {
						isRelevant = true;
						isFar = true;
					}
				} else {
					isRelevant = IsActorRelevantToPeer(rp, s.Pos, state.IsRelevant, playerPositions);
				}

				if (!state.IsKnown) {
					if (!isRelevant) {
						continue;
					}
					MemoryStream packet;
					InitializeCreateRemoteActorPacket(packet, s.ActorID, s.Actor);
					_networkManager->SendTo(rp.RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::CreateRemoteActor, packet);
					state = {};
				}

				if (!isRelevant) {
					if (state.IsRelevant || resync) {
						// Hidden and moved away, without saying where it really is
						body.WriteVariableUint32(s.ActorID);
						body.WriteValue<std::uint8_t>(0x01 | 0x40 | 0x80);
						body.WriteValueAsLE<std::int32_t>(ParkedPosX);
						body.WriteValueAsLE<std::int32_t>(ParkedPosY);
						body.WriteValue<std::uint8_t>(0);
						actorCount++;

						state.IsRelevant = false;
						state.HasState = false;
						state.DrawsSent = false;
					}
					continue;
				}

				bool wasParked = !state.IsRelevant;
				if (isFar && !resync && !wasParked && !s.JustWarped && state.HasState && ((_lastUpdated + s.ActorID) % FarPlayerUpdateInterval) != 0) {
					continue;
				}

				if (s.HasDraws) {
					appendDraws(s, state);
				}

				bool sendAll = (resync || !state.HasState);
				bool positionChanged = (sendAll || s.IsPlayer || s.PosX != state.LastPosX || s.PosY != state.LastPosY);
				bool pauseChanged = ((s.Flags ^ state.LastFlags) & 0x08) != 0;
				bool isPaused = (s.Flags & 0x08) != 0;
				bool animationChanged = (sendAll || s.IsPlayer || s.Animation != state.LastAnimation || s.Rotation != state.LastRotation ||
					s.ScaleX != state.LastScaleX || s.ScaleY != state.LastScaleY || s.RendererType != state.LastRendererType ||
					s.Alpha != state.LastAlpha || s.AnimStarts != state.LastAnimStarts || s.IsTransition != state.LastIsTransition ||
					s.AnimDuration != state.LastAnimDuration || pauseChanged || (isPaused && s.AnimFrame != state.LastAnimFrame));
				bool lightsChanged = (sendAll || s.LightsHash != state.LastLightsHash);
				bool warped = (wasParked || s.JustWarped);
				if (!positionChanged && !animationChanged && !lightsChanged && !warped && s.Flags == state.LastFlags) {
					continue;
				}

				std::uint8_t flags = s.Flags;
				if (positionChanged) {
					flags |= 0x01;
				}
				if (animationChanged) {
					flags |= 0x02;
				}
				if (warped) {
					flags |= 0x40;
				}
				if (lightsChanged) {
					flags |= 0x80;
				}

				body.WriteVariableUint32(s.ActorID);
				body.WriteValue<std::uint8_t>(flags);
				if (positionChanged) {
					body.WriteValueAsLE<std::int32_t>(rp.IsSpectating ? s.ShownPosX : s.PosX);
					body.WriteValueAsLE<std::int32_t>(rp.IsSpectating ? s.ShownPosY : s.PosY);
					state.LastPosX = s.PosX;
					state.LastPosY = s.PosY;
				}
				if (animationChanged) {
					body.WriteVariableUint32(s.Animation);
					body.WriteValueAsLE<std::uint16_t>(s.Rotation);
					body.WriteValueAsLE<std::uint16_t>(s.ScaleX);
					body.WriteValueAsLE<std::uint16_t>(s.ScaleY);
					body.WriteValue<std::uint8_t>(s.RendererType);
					body.WriteValue<std::uint8_t>(s.Alpha);
					body.WriteValue<std::uint8_t>(s.AnimStarts);
					body.WriteVariableUint32((s.AnimDuration << 1) | (s.IsTransition ? 1 : 0));
					body.WriteVariableUint32(s.AnimFrame);
					state.LastAlpha = s.Alpha;
					state.LastAnimStarts = s.AnimStarts;
					state.LastAnimDuration = s.AnimDuration;
					state.LastIsTransition = s.IsTransition;
					state.LastAnimFrame = s.AnimFrame;
					state.LastAnimation = s.Animation;
					state.LastRotation = s.Rotation;
					state.LastScaleX = s.ScaleX;
					state.LastScaleY = s.ScaleY;
					state.LastRendererType = s.RendererType;
				}
				if (lightsChanged) {
					body.Write(lightBlocks.data() + s.LightsOffset, s.LightsSize);
					state.LastLightsHash = s.LightsHash;
				}
				actorCount++;

				state.IsRelevant = true;
				state.HasState = true;
				state.LastFlags = s.Flags;
			}

			// An empty update is still sent, a missing one makes the client ask for a full resync
			MemoryStream header(30);
			header.WriteVariableUint32(_lastUpdated);
			header.WriteVariableUint64((std::uint64_t)_elapsedFrames);
			header.WriteVariableUint64((std::uint64_t)now);
			header.WriteVariableUint32((actorCount << 1) | (resync ? 1 : 0));

			MemoryStream packetCompressed(1024);
			{
				DeflateWriter dw(packetCompressed);
				dw.Write(header.GetBuffer(), header.GetSize());
				dw.Write(body.GetBuffer(), body.GetSize());
			}

			totalSize += header.GetSize() + body.GetSize();
			totalCompressedSize += packetCompressed.GetSize();

			_networkManager->SendTo(rp.RemotePeer, resync ? NetworkChannel::Main : NetworkChannel::UnreliableUpdates,
				(std::uint8_t)ServerPacketType::UpdateAllActors, packetCompressed);

			if (drawsCount > 0) {
				MemoryStream drawsHeader(12);
				drawsHeader.WriteVariableUint32(_lastUpdated);
				drawsHeader.WriteVariableUint32(drawsCount);

				MemoryStream drawsCompressed(256);
				{
					DeflateWriter dw(drawsCompressed);
					dw.Write(drawsHeader.GetBuffer(), drawsHeader.GetSize());
					dw.Write(drawsBody.GetBuffer(), drawsBody.GetSize());
				}
				totalSize += drawsHeader.GetSize() + drawsBody.GetSize();
				totalCompressedSize += drawsCompressed.GetSize();

				_networkManager->SendTo(rp.RemotePeer, resync ? NetworkChannel::Main : NetworkChannel::UnreliableUpdates,
					(std::uint8_t)ServerPacketType::UpdateObjectDraws, drawsCompressed);
			}
		}

		if (_peerReplication.size() > peers.size()) {
			SmallVector<Peer, 4> stalePeers;
			for (const auto& [peer, replication] : _peerReplication) {
				if (replication.LastUpdated != _lastUpdated) {
					stalePeers.push_back(peer);
				}
			}
			for (const auto& peer : stalePeers) {
				_peerReplication.erase(peer);
			}
		}

#if defined(DEATH_DEBUG)
		_debugUpdateBytesPerSec = lerp(_debugUpdateBytesPerSec, (float)totalCompressedSize * UpdatesPerSecond, 0.04f * timeMult);
#endif
#if defined(DEATH_DEBUG) && defined(WITH_IMGUI)
		_updatePacketSize[_plotIndex] = (float)totalSize;
		_updatePacketMaxSize = std::max(_updatePacketMaxSize, _updatePacketSize[_plotIndex]);
		_compressedUpdatePacketSize[_plotIndex] = (float)totalCompressedSize;
#endif

		_lastUpdated++;
		_forceResyncPending = false;
	}

	void MpLevelHandler::CollectReplicationPeers(SmallVectorImpl<ReplicationPeer>& peers)
	{
		peers.clear();
		for (const auto& [peer, peerDesc] : _networkManager->GetPeers()) {
			if (peerDesc->RemotePeer && peerDesc->LevelState >= PeerLevelState::LevelSynchronized) {
				bool isSpectating = ((peerDesc->IsSpectating & SpectateMode::Mask) != SpectateMode::None);
				peers.push_back(ReplicationPeer{peer, peerDesc->Player, isSpectating});
			}
		}
	}

	void MpLevelHandler::CollectPlayerPositions(SmallVectorImpl<Vector2f>& positions) const
	{
		positions.clear();
		for (Actors::Player* player : _players) {
			if (static_cast<PlayerOnServer*>(player)->_playerType != PlayerType::Spectate) {
				positions.push_back(player->_pos);
			}
		}
	}

	bool MpLevelHandler::IsRelevantToPeer(const PeerDescriptor& peerDesc, Vector2f pos) const
	{
		return (peerDesc.Player != nullptr && IsWithinRelevance(peerDesc.Player->_pos, pos, true));
	}

	bool MpLevelHandler::IsWithinRelevance(Vector2f center, Vector2f pos, bool wasRelevant) const
	{
		// The box grows with the largest view a peer may have
		float halfWidth = (wasRelevant ? RelevanceLeaveHalfWidth : RelevanceEnterHalfWidth) * _relevanceScale.X;
		float halfHeight = (wasRelevant ? RelevanceLeaveHalfHeight : RelevanceEnterHalfHeight) * _relevanceScale.Y;
		return (std::abs(pos.X - center.X) <= halfWidth && std::abs(pos.Y - center.Y) <= halfHeight);
	}

	bool MpLevelHandler::IsActorRelevantToPeer(const ReplicationPeer& rp, Vector2f pos, bool wasRelevant, ArrayView<const Vector2f> playerPositions) const
	{
		// Nothing is drawn before the peer spawns
		if (rp.Player == nullptr) {
			return false;
		}
		if (IsWithinRelevance(rp.Player->_pos, pos, wasRelevant)) {
			return true;
		}
		if (rp.IsSpectating) {
			// Around every player, so a spectator cutting to another one sees its surroundings right away
			for (Vector2f playerPos : playerPositions) {
				if (IsWithinRelevance(playerPos, pos, wasRelevant)) {
					return true;
				}
			}
		}
		return false;
	}

	bool MpLevelHandler::IsActorKnownByPeer(const Peer& peer, std::uint32_t actorId) const
	{
		auto it = _peerReplication.find(peer);
		if (it == _peerReplication.end()) {
			return true;
		}
		auto it2 = it->second.Actors.find(actorId);
		return (it2 == it->second.Actors.end() || it2->second.IsKnown);
	}

	void MpLevelHandler::RevealActorToAllPeers(Actors::ActorBase* actor, std::uint32_t actorId)
	{
		MemoryStream packet;
		for (auto& [peer, replication] : _peerReplication) {
			auto it = replication.Actors.find(actorId);
			if (it == replication.Actors.end() || (it->second.IsKnown && it->second.IsRelevant)) {
				continue;
			}

			if (packet.GetSize() == 0) {
				InitializeCreateRemoteActorPacket(packet, actorId, actor);
			}
			if (it->second.IsKnown) {
				// The parked copy is hidden, so it's replaced with a new one
				MemoryStream packetDestroy(4);
				packetDestroy.WriteVariableUint32(actorId);
				_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::DestroyRemoteActor, packetDestroy);
			}
			_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::CreateRemoteActor, packet);
			it->second = {};
		}
	}

	void MpLevelHandler::ForgetReplicatedActor(std::uint32_t actorId)
	{
		for (auto& [peer, replication] : _peerReplication) {
			replication.Actors.erase(actorId);
		}
	}

	void MpLevelHandler::SynchronizePeers(float timeMult)
	{
		for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
			if (!peerDesc->IsAuthenticated) {
				continue;
			}

			if (peerDesc->LevelState == PeerLevelState::LevelLoaded) {
				if DEATH_LIKELY(peerDesc != nullptr && peerDesc->PreferredPlayerType != PlayerType::None) {
					peerDesc->LevelState = PeerLevelState::PlayerReady;
				} else {
					peerDesc->LevelState = PeerLevelState::LevelSynchronized;
				}

				LOGI("Syncing peer \"{}\" [{}]", peerDesc->PlayerName, peer);

				// Sync the game mode (incl. the team-coloring flag) to this peer BEFORE the remote actors below and
				// before its own player spawns next tick (PlayerReady branch). The client decides at spawn time whether
				// to load player sprites indexed (recolorable) based on the effective fur color, which depends on this
				// flag - if it arrived only at round start (after spawn), default-color players would load non-indexed
				// and could never be team-recolored. Reliable-ordered channel guarantees it lands first.
				SynchronizeGameMode();

				// TODO: Send positions only to the newly connected player
				CalculatePositionInRound(true);

				// Synchronize level state
				{
					MemoryStream packet;
					InitializeLevelStatePacket(packet);
					_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);

					if (_overtimeStarted) {
						MemoryStream packetOvertime;
						InitializeOvertimePacket(packetOvertime);
						_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packetOvertime);
					}

					MemoryStream packetWater;
					InitializeWaterLevelPacket(packetWater);
					_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packetWater);
				}

				// Synchronize tilemap
				{
					// TODO: Use deflate compression here?
					MemoryStream packet(40 * 1024);
					_tileMap->SerializeResumableToStream(packet);
					_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::SyncTileMap, packet);
					SendSpecialTriggersToPeer(peer);
				}

				// Synchronize weather - the peer applied whatever the level file specifies when it loaded, which is
				// stale if an AreaWeather tile or a script has changed it since (those only run on the server)
				{
					MemoryStream packet(3);
					packet.WriteValue<std::uint8_t>((std::uint8_t)LevelPropertyType::Weather);
					packet.WriteValue<std::uint8_t>((std::uint8_t)_weatherType);
					packet.WriteValue<std::uint8_t>(_weatherIntensity);

					_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
				}

				// A peer that joins while an admin has the spectators focused is locked as soon as it spectates
				if (_spectateFocusActorId != SpectateFreeCamera) {
					MemoryStream packet(6);
					packet.WriteValue<std::uint8_t>((std::uint8_t)LevelPropertyType::SpectateFocus);
					packet.WriteVariableUint32(_spectateFocusActorId + 1);

					_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
				}

				// Synchronize music, a level script can change the default one too
				if (_musicCurrentPath != _levelMusicPath) {
					MemoryStream packet(6 + _musicCurrentPath.size());
					packet.WriteValue<std::uint8_t>((std::uint8_t)LevelPropertyType::Music);
					packet.WriteValue<std::uint8_t>(_musicCurrentPath == _musicDefaultPath ? 0x01 : 0x00);
					packet.WriteVariableUint32((std::uint32_t)_musicCurrentPath.size());
					packet.Write(_musicCurrentPath.data(), (std::uint32_t)_musicCurrentPath.size());

					_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
				}

				// Synchronize the track for the minimap (only if the server allows the minimap - in race modes the
				// ranking uses the checkpoints server-side regardless)
				if (IsMinimapAllowed() && !_orderedRaceCheckpoints.empty()) {
					MemoryStream packet(24 + _orderedRaceCheckpoints.size() * 9 + _raceStartMarkers.size() * 8);
					packet.WriteVariableInt32(_minimapBoundsMin.X);
					packet.WriteVariableInt32(_minimapBoundsMin.Y);
					packet.WriteVariableInt32(_minimapBoundsMax.X);
					packet.WriteVariableInt32(_minimapBoundsMax.Y);
					packet.WriteVariableUint32((std::uint32_t)_orderedRaceCheckpoints.size());
					for (const auto& cp : _orderedRaceCheckpoints) {
						packet.WriteVariableInt32(cp.Tile.X);
						packet.WriteVariableInt32(cp.Tile.Y);
						packet.WriteVariableUint32(cp.Order);
						packet.WriteValue<std::uint8_t>(cp.Group);
					}
					packet.WriteVariableUint32((std::uint32_t)_raceStartMarkers.size());
					for (const auto& m : _raceStartMarkers) {
						packet.WriteVariableInt32(m.X);
						packet.WriteVariableInt32(m.Y);
					}

					_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::SyncMinimapTrack, packet);
				}

				// Synchronize actors
				for (Actors::Player* otherPlayer : _players) {
					auto* mpOtherPlayer = static_cast<MpPlayer*>(otherPlayer);
					auto otherPeerDesc = mpOtherPlayer->GetPeerDescriptor();

					String metadataPath = fs::FromNativeSeparators(mpOtherPlayer->_metadata->Path);

					MemoryStream packet;
					InitializeCreateRemoteActorPacket(packet, mpOtherPlayer->_playerIndex, mpOtherPlayer);

					_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::CreateRemoteActor, packet);
					
					MemoryStream packet2;
					InitializeMarkRemoteActorAsPlayerPacket(packet2, mpOtherPlayer->_playerIndex, *otherPeerDesc);

					_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::MarkRemoteActorAsPlayer, packet2);

					// Spectators are left out of the minimap and of the spectator follow cycle, which the joining
					// peer can only tell from this (their actor exists like any other player's, it just never moves)
					if (otherPeerDesc->IsSpectating != SpectateMode::None) {
						MemoryStream packetSpectate(6);
						packetSpectate.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Spectate);
						packetSpectate.WriteVariableUint32(mpOtherPlayer->_playerIndex);
						packetSpectate.WriteValue<std::uint8_t>((std::uint8_t)otherPeerDesc->IsSpectating);
						_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packetSpectate);
					}

					// If this player currently has an active shield, sync it so the joining peer renders the
					// decoration right away (shields are otherwise only broadcast when they change, which this
					// late joiner missed). The CreateRemoteActor above is sent first, so the actor already exists.
					if (mpOtherPlayer->_activeShield != ShieldType::None && mpOtherPlayer->_activeShieldTime > 0.0f) {
						MemoryStream packet3(10);
						packet3.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Shield);
						packet3.WriteVariableUint32(mpOtherPlayer->_playerIndex);
						packet3.WriteValue<std::uint8_t>((std::uint8_t)mpOtherPlayer->_activeShield);
						packet3.WriteVariableInt32((std::int32_t)mpOtherPlayer->_activeShieldTime);
						_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet3);
					}

					// The same for a sugar rush in progress - the white renderer comes with the actor updates, but the
					// star trail is only started by this
					if (mpOtherPlayer->_sugarRushLeft > 0.0f) {
						MemoryStream packet4(10);
						packet4.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::SugarRush);
						packet4.WriteVariableUint32(mpOtherPlayer->_playerIndex);
						packet4.WriteVariableInt32((std::int32_t)mpOtherPlayer->_sugarRushLeft);
						_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet4);
					}

					std::int32_t spriteMode = static_cast<PlayerOnServer*>(mpOtherPlayer)->_spriteModeLastSent;
					if (spriteMode >= 0) {
						MemoryStream packet5(10);
						packet5.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::SpriteMode);
						packet5.WriteVariableUint32(mpOtherPlayer->_playerIndex);
						packet5.WriteVariableInt32(spriteMode);
						_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet5);
					}
				}

				// A peer without its player has nothing drawn, so everything else is created once it spawns, near it only
				auto& replication = _peerReplication[peer];
				replication = {};

				// TODO: Does this need to be locked?
				std::unique_lock lock(_lock);
				for (const auto& [remotingActor, remotingActorInfo] : _remotingActors) {
					// Not by its class, a script may have made it, which can't be made of the event map (see StartRemoting())
					if DEATH_UNLIKELY(remotingActorInfo.IsMirrored) {
						Vector2i originTile = remotingActor->_originTile;
						const auto& eventTile = _eventMap->GetEventTile(originTile.X, originTile.Y);
						if (eventTile.Event != EventType::Empty) {
							MemoryStream packet(24 + Events::EventSpawner::SpawnParamsSize);
							packet.WriteVariableUint32(remotingActorInfo.ActorID);
							packet.WriteVariableUint32((std::uint32_t)eventTile.Event);
							packet.Write(eventTile.EventParams, Events::EventSpawner::SpawnParamsSize);
							packet.WriteVariableUint32((std::uint32_t)eventTile.EventFlags);
							packet.WriteVariableInt32((std::int32_t)originTile.X);
							packet.WriteVariableInt32((std::int32_t)originTile.Y);
							packet.WriteVariableInt32((std::int32_t)remotingActor->_renderer.GetLayer());

							_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::CreateMirroredActor, packet);

							auto* pole = runtime_cast<Actors::Solid::Pole>(remotingActor);
							if (pole != nullptr && pole->GetFallDirection() != Actors::Solid::Pole::FallDirection::None) {
								// Fallen before the peer came, it falls there once more
								auto direction = (pole->_renderer.GetRotation() < 0.0f ? Actors::Solid::Pole::FallDirection::Left : Actors::Solid::Pole::FallDirection::Right);
								MemoryStream packetFall(5);
								packetFall.WriteVariableUint32(remotingActorInfo.ActorID);
								packetFall.WriteValue<std::uint8_t>((std::uint8_t)direction);
								_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::Rpc, packetFall);
							}
						}
					} else {
						auto& state = replication.Actors[remotingActorInfo.ActorID];
						state.IsKnown = false;
						state.IsRelevant = false;
					}
				}
			} else if (peerDesc->LevelState == PeerLevelState::PlayerReady) {
				auto& serverConfig = _networkManager->GetServerConfiguration();
				bool canSpawn = CanSpawnPlayers();

				// A reconnecting player who left while spectating resumes as a spectator (the descriptor keeps
				// the mode, see the reclaim in GameEventHandler), through the same spectator spawn below. So does a
				// player who chose to spectate in the previous level; a mode forced there is cleared in Initialize().
				const bool resumeAsSpectator = ((peerDesc->IsSpectating & SpectateMode::Mask) != SpectateMode::None);
				// A client that doesn't run the script of the level can only watch it
				const bool scriptsMissing = IsScriptMissingFor(*peerDesc);
				if (resumeAsSpectator || scriptsMissing) {
					canSpawn = false;
				}

				peerDesc->LevelState = PeerLevelState::PlayerSpawned;

				if DEATH_LIKELY(canSpawn) {
					// Co-op keeps a shared checkpoint, so a player joining or arriving in a new level starts there
					bool spawnedAtCheckpoint = (serverConfig.GameMode == MpGameMode::Cooperation && _lastCheckpointPos != Vector2f::Zero);

					std::uint8_t playerIndex = FindFreePlayerId();
					LOGI("Spawning player {} \"{}\" [{}]", playerIndex, peerDesc->PlayerName, peer);

					std::shared_ptr<Actors::Multiplayer::RemotePlayerOnServer> player = std::make_shared<Actors::Multiplayer::RemotePlayerOnServer>(peerDesc);
					// Before activating, so the player is recolored for the team and starts at a position of it
					ResolveTeamOfNewPlayer(player.get());
					Vector2f checkpointPos = (spawnedAtCheckpoint ? _lastCheckpointPos : GetSpawnPoint(peerDesc->PreferredPlayerType, peerDesc->Team));
					Vector2f spawnPosition = KeepInLimitedView(checkpointPos);
					std::uint8_t playerParams[2] = { (std::uint8_t)peerDesc->PreferredPlayerType, (std::uint8_t)playerIndex };
					player->OnActivated(Actors::ActorActivationDetails(
						this,
						Vector3i((std::int32_t)spawnPosition.X, (std::int32_t)spawnPosition.Y, PlayerZ - playerIndex),
						playerParams
					));
					// Where it comes back after a death, it can be spawned next to somebody else
					player->_checkpointPos = checkpointPos;
					ApplyInitialHealth(player.get());
					ApplyCarriedHealth(player.get());

					// Spawning as a real player clears any stale spectate state (e.g., carried over from a previous
					// round or a reconnect), otherwise the player would be treated as spectating despite being active
					peerDesc->IsSpectating = SpectateMode::None;

					// Apply join cooldown if joining mid-round
					if (IsCompetitiveRoundRunning() && serverConfig.JoinCooldownSecs > 0) {
						peerDesc->JoinCooldownFrames = serverConfig.JoinCooldownSecs * FrameTimer::FramesPerSecond;
						player->_controllableExternal = false;
					} else {
						peerDesc->JoinCooldownFrames = 0.0f;
						player->_controllableExternal = _controllableExternal;
					}

					peerDesc->LapsElapsedFrames = _elapsedFrames;
					peerDesc->LapStarted = TimeStamp::Now();
					peerDesc->SpawnedFrames = _elapsedFrames;

					Actors::Multiplayer::RemotePlayerOnServer* ptr = player.get();
					_players.push_back(ptr);

					_suppressRemoting = true;
					AddActor(player);
					_suppressRemoting = false;

					ApplyGameModeToPlayer(serverConfig.GameMode, ptr);
					if (_gameMode != nullptr && _levelState == LevelState::Running) {
						_gameMode->OnPlayerSpawned(*this, ptr);
					}

					if (_autoWeightTreasure && (serverConfig.GameMode == MpGameMode::TreasureHunt || serverConfig.GameMode == MpGameMode::TeamTreasureHunt)) {
						SynchronizeGameMode();
					}

					// Spawn the player also on the remote side
					{
						std::uint8_t flags = 0;
						if (player->_controllable) {
							flags |= 0x01;
						}
						if (player->_controllableExternal) {
							flags |= 0x02;
						}

						MemoryStream packet(16);
						packet.WriteVariableUint32(playerIndex);
						packet.WriteValue<std::uint8_t>((std::uint8_t)player->_playerType);
						packet.WriteVariableInt32(player->_health);
						packet.WriteValue<std::uint8_t>(flags);
						packet.WriteValue<std::uint8_t>(peerDesc->Team);
						packet.WriteVariableInt32((std::int32_t)player->_pos.X);
						packet.WriteVariableInt32((std::int32_t)player->_pos.Y);
						// Forward carried-over progression (co-op level change / reconnect) to the client so it doesn't
						// start fresh; for a normal join there is none (flag = 0). The server-side player applies it in
						// MpPlayer::OnActivatedAsync (after the base reset); clear the flag once it has been serialized
						// so a later in-level respawn doesn't re-send/re-apply it.
						bool hadCarryOver = peerDesc->HasCarryOver;
						packet.WriteValue<std::uint8_t>(hadCarryOver ? 1 : 0);
						if (hadCarryOver) {
							WriteCarryOver(packet, peerDesc->CarryOver);
						}
						peerDesc->HasCarryOver = false;

						_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::CreateControllablePlayer, packet);

						// Ammo and upgrades are otherwise only pushed when they change, so confirm the restored
						// inventory explicitly - the client and the server must agree on what the player can fire
						if (hadCarryOver) {
							SyncPlayerInventoryToPeer(ptr);
						}
						SendPlayerStatsToPeer(ptr);
					}

					if (spawnedAtCheckpoint) {
						// Spawning into the shared co-op checkpoint means inheriting the light it was activated in; the
						// fresh actor was activated with the level default (Player::OnActivatedAsync). The base is
						// called directly and the client is told in a single packet, so the light isn't sent twice.
						ptr->SetCheckpointAmbientLight(_lastCheckpointLight);
						LevelHandler::SetAmbientLight(ptr, _lastCheckpointLight);
						HandlePlayerSetAmbientLight(ptr, _lastCheckpointLight, /*applyNow:*/ true, /*asCheckpoint:*/ true);
					}

					// The player is invulnerable for a short time after spawning
					ptr->SetInvulnerability(serverConfig.SpawnInvulnerableSecs * FrameTimer::FramesPerSecond, Actors::Player::InvulnerableType::Blinking);

					if (_limitCameraLeft != 0 || _limitCameraWidth != 0) {
						Vector2f otherPlayerPos;
						for (auto* otherPlayer : _players) {
							if (otherPlayer != ptr) {
								otherPlayerPos = otherPlayer->_pos;
								break;
							}
						}

						SendCameraLimit(*peerDesc, otherPlayerPos, _limitCameraLeft, _limitCameraWidth);
					}

					// Create the player also on all other clients
					{
						MemoryStream packet;
						InitializeCreateRemoteActorPacket(packet, playerIndex, player.get());

						_networkManager->SendTo([this, self = peer](const Peer& peer) {
							if (peer == self) {
								return false;
							}
							auto peerDesc = _networkManager->GetPeerDescriptor(peer);
							return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
						}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::CreateRemoteActor, packet);
					}

					{
						MemoryStream packet;
						InitializeMarkRemoteActorAsPlayerPacket(packet, playerIndex, *peerDesc);

						_networkManager->SendTo([this](const Peer& peer) {
							auto peerDesc = _networkManager->GetPeerDescriptor(peer);
							return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
						}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::MarkRemoteActorAsPlayer, packet);
					}

					if DEATH_UNLIKELY(_levelState == LevelState::WaitingForMinPlayers) {
						// Count only actual combatants - spectators don't satisfy the minimum, and the round-start
						// path (PreGame) also uses GetNonSpectatePlayerCount(), so both must agree
						_waitingForPlayerCount = (std::int32_t)serverConfig.MinPlayerCount - GetNonSpectatePlayerCount();
						SendLevelStateToAllPlayers();
					}
				} else {
					// Cannot spawn as normal player, spawn as spectate player instead
					Vector2f spawnPosition = GetSpawnPoint(peerDesc->PreferredPlayerType, peerDesc->Team);

					std::uint8_t playerIndex = FindFreePlayerId();
					LOGI("Spawning player {} \"{}\" [{}] as spectator", playerIndex, peerDesc->PlayerName, peer);

					std::shared_ptr<Actors::Multiplayer::RemotePlayerOnServer> player = std::make_shared<Actors::Multiplayer::RemotePlayerOnServer>(peerDesc);
					std::uint8_t playerParams[2] = { (std::uint8_t)PlayerType::Spectate, (std::uint8_t)playerIndex };
					player->OnActivated(Actors::ActorActivationDetails(
						this,
						Vector3i((std::int32_t)spawnPosition.X, (std::int32_t)spawnPosition.Y, PlayerZ - playerIndex),
						playerParams
					));
					// The health is left at the spectator's zero (see Player::OnActivatedAsync()), the same as a spectator
					// made by SetPlayerSpectateMode(). With any health it counted as a living player - enemies aimed at it,
					// and a co-op boss fight never rolled back once all the players had died, somebody was still "alive".
					player->_controllableExternal = true;

					// Set spectate mode - forced by the round, unless the player asked for it before (a reconnecting
					// spectator), whose request is kept so they can leave it the same way
					if (!resumeAsSpectator) {
						peerDesc->IsSpectating = SpectateMode::Forced;
					}
					if (serverConfig.EnableFreeCamera) {
						peerDesc->IsSpectating |= SpectateMode::FreeCamera;
					}

					Actors::Multiplayer::RemotePlayerOnServer* ptr = player.get();
					_players.push_back(ptr);

					_suppressRemoting = true;
					AddActor(player);
					_suppressRemoting = false;

					peerDesc->Player = ptr;

					// Spawn the spectate player on the remote side
					{
						std::uint8_t flags = 0;
						if (player->_controllable) {
							flags |= 0x01;
						}
						if (player->_controllableExternal) {
							flags |= 0x02;
						}

						MemoryStream packet(16);
						packet.WriteVariableUint32(playerIndex);
						packet.WriteValue<std::uint8_t>((std::uint8_t)player->_playerType);
						packet.WriteVariableInt32(player->_health);
						packet.WriteValue<std::uint8_t>(flags);
						packet.WriteValue<std::uint8_t>(peerDesc->Team);
						packet.WriteVariableInt32((std::int32_t)player->_pos.X);
						packet.WriteVariableInt32((std::int32_t)player->_pos.Y);
						// Forward carried-over progression (co-op level change / reconnect) to the client so it doesn't
						// start fresh; for a normal join there is none (flag = 0). The server-side player applies it in
						// MpPlayer::OnActivatedAsync (after the base reset); clear the flag once it has been serialized
						// so a later in-level respawn doesn't re-send/re-apply it.
						packet.WriteValue<std::uint8_t>(peerDesc->HasCarryOver ? 1 : 0);
						if (peerDesc->HasCarryOver) {
							WriteCarryOver(packet, peerDesc->CarryOver);
						}
						peerDesc->HasCarryOver = false;

						_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::CreateControllablePlayer, packet);
					}

					// Notify client about spectate mode
					{
						MemoryStream packet(6);
						packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Spectate);
						packet.WriteVariableUint32(playerIndex);
						packet.WriteValue<std::uint8_t>((std::uint8_t)peerDesc->IsSpectating);
						_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
					}

					BroadcastPlayerSpectateState(ptr);

					if (scriptsMissing) {
						SendServerMessage(peer, ServerMessageDisplay::Alert, UI::MessageLevel::Info, ServerMessage(ServerMessageType::ScriptsDisabledSpectate));
						SendMessage(peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::ScriptsDisabledHelp));
					}
				}
			}
		}
	}

	void MpLevelHandler::UpdatePeerCooldowns(PeerDescriptor& peerDesc, float timeMult)
	{
		if (peerDesc.TeamSwitchCooldown > 0.0f) {
			peerDesc.TeamSwitchCooldown -= timeMult;
		}
		if (peerDesc.RespawnCooldownFrames > 0.0f) {
			peerDesc.RespawnCooldownFrames -= timeMult;
		}

		if DEATH_UNLIKELY(peerDesc.Player != nullptr && peerDesc.JoinCooldownFrames > 0.0f) {
			peerDesc.JoinCooldownFrames -= timeMult;
			if (peerDesc.JoinCooldownFrames <= 0.0f) {
				// Join cooldown expired, make the player controllable
				peerDesc.Player->_controllableExternal = true;

				if (peerDesc.RemotePeer) {
					MemoryStream packet(6);
					packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Controllable);
					packet.WriteVariableUint32(peerDesc.Player->_playerIndex);
					packet.WriteValue<std::uint8_t>(1);
					_networkManager->SendTo(peerDesc.RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
				}
			}
		}
	}

	std::uint32_t MpLevelHandler::FindFreeActorId()
	{
		for (std::uint32_t i = UINT8_MAX + 1; i < UINT32_MAX - 1; i++) {
			if (!_remoteActors.contains(i)) {
				return i;
			}
		}

		return UINT32_MAX;
	}

	std::uint8_t MpLevelHandler::FindFreePlayerId()
	{
		// Reserve ID 0 for the local player
		std::size_t count = _players.size();
		for (std::uint8_t i = 1; i < UINT8_MAX - 1; i++) {
			bool found = false;
			for (std::size_t j = 0; j < count; j++) {
				if (_players[j]->_playerIndex == i) {
					found = true;
					break;
				}
			}

			if (!found) {
				return i;
			}
		}

		return UINT8_MAX;
	}

	std::int32_t MpLevelHandler::GetNonSpectatePlayerCount()
	{
		std::int32_t count = 0;
		for (auto* player : _players) {
			if (player->_playerType != PlayerType::Spectate) {
				count++;
			}
		}
		return count;
	}

	bool MpLevelHandler::IsLocalPlayer(Actors::ActorBase* actor)
	{
		return (runtime_cast<Actors::Multiplayer::LocalPlayerOnServer>(actor) ||
				runtime_cast<Actors::Multiplayer::RemotablePlayer>(actor));
	}

	void MpLevelHandler::ApplyGameModeToAllPlayers(MpGameMode gameMode)
	{
		// Keep the active game-mode rules object in sync with the selected mode. This is the single point through
		// which the game mode is (re)applied, so it is also where the IGameMode is (re)built. It stays null for modes
		// not yet migrated to IGameMode, in which case callers fall back to the legacy switch-based logic.
		_gameMode = CreateGameMode(gameMode);
		ActivateDifficultyEvents(gameMode);
		_eventSpawner.SetExtraLivesReplaced(!IsLocalSession() && gameMode == MpGameMode::Cooperation);

		if (gameMode == MpGameMode::Cooperation) {
			// Everyone in a single team
			for (auto* player : _players) {
				static_cast<MpPlayer*>(player)->GetPeerDescriptor()->Team = 0;
			}
			return;
		}

		if (!IsTeamGameMode(gameMode)) {
			// Each player is in their own team (free-for-all)
			for (auto* player : _players) {
				std::int32_t playerIdx = player->_playerIndex;
				DEATH_DEBUG_ASSERT(0 <= playerIdx && playerIdx < UINT8_MAX);
				static_cast<MpPlayer*>(player)->GetPeerDescriptor()->Team = (std::uint8_t)playerIdx;
			}
			return;
		}

		// Team mode: (re)distribute players into balanced teams, honoring per-player preferences where they
		// keep the teams balanced. Players whose team was forced (TeamLocked) keep it. Unassigned players are
		// marked out of range so the incremental balancing in ResolveTeam() doesn't count them prematurely.
		std::uint8_t teamCount = GetTeamCount();
		SmallVector<MpPlayer*, 0> toAssign;
		for (auto* player : _players) {
			if (player->_playerType == PlayerType::Spectate) {
				continue;
			}
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();
			if (peerDesc->TeamLocked && peerDesc->Team < teamCount) {
				continue;
			}
			peerDesc->Team = NoPreferredTeam;
			toAssign.push_back(mpPlayer);
		}

		Random().Shuffle(arrayView(toAssign));

		for (auto* mpPlayer : toAssign) {
			auto peerDesc = mpPlayer->GetPeerDescriptor();
			peerDesc->Team = ResolveTeam(mpPlayer, peerDesc->PreferredTeam);
		}

		// Broadcast every player's (re)assigned team so all clients update their team colors, nametags and
		// scoreboard - SynchronizeGameMode only tells each peer its own team, not the others'. This also recolors
		// the host's own view (a no-op when team coloring is off or on a headless server).
		for (auto* player : _players) {
			BroadcastPlayerTeam(static_cast<MpPlayer*>(player));
		}
	}

	void MpLevelHandler::ResolveTeamOfNewPlayer(MpPlayer* player)
	{
		if (IsTeamGameMode(GetGameMode())) {
			auto peerDesc = player->GetPeerDescriptor();
			peerDesc->Team = ResolveTeam(player, peerDesc->PreferredTeam);
		}
	}

	void MpLevelHandler::ApplyGameModeToPlayer(MpGameMode gameMode, Actors::Player* player)
	{
		auto* mpPlayer = static_cast<MpPlayer*>(player);
		if (!IsTeamGameMode(gameMode)) {
			// The team of a team mode was resolved before the player was spawned, and the others know it already
			auto peerDesc = mpPlayer->GetPeerDescriptor();
			peerDesc->Team = ResolveTeam(mpPlayer, peerDesc->PreferredTeam);
		}
		// Recolor for the assigned team (no-op when team coloring is off or on a headless server)
		player->RefreshColorPalette();
	}

	std::uint8_t MpLevelHandler::GetTeamCount() const
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();
		std::uint8_t count = serverConfig.TeamCount;
		if (count < 2) {
			count = 2;
		} else if (count > MaxTeamCount) {
			count = MaxTeamCount;
		}
		return count;
	}

	std::uint8_t MpLevelHandler::FindSmallestTeam(MpPlayer* exclude)
	{
		std::uint8_t teamCount = GetTeamCount();
		std::int32_t counts[MaxTeamCount] = {};
		for (auto* player : _players) {
			if (player == exclude || player->_playerType == PlayerType::Spectate) {
				continue;
			}
			std::uint8_t team = static_cast<MpPlayer*>(player)->GetPeerDescriptor()->Team;
			if (team < teamCount) {
				counts[team]++;
			}
		}

		// Find the smallest team(s); break ties randomly so repeated joins don't always stack the same team
		std::int32_t minCount = INT32_MAX;
		for (std::uint8_t team = 0; team < teamCount; team++) {
			if (counts[team] < minCount) {
				minCount = counts[team];
			}
		}
		SmallVector<std::uint8_t, MaxTeamCount> smallest;
		for (std::uint8_t team = 0; team < teamCount; team++) {
			if (counts[team] == minCount) {
				smallest.push_back(team);
			}
		}
		return smallest[Random().Next(0, smallest.size())];
	}

	std::uint8_t MpLevelHandler::ResolveTeam(MpPlayer* player, std::uint8_t requested)
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.GameMode == MpGameMode::Cooperation) {
			// Everyone in a single team
			return 0;
		}
		if (!IsTeamGameMode(serverConfig.GameMode)) {
			// Each player is in their own team (free-for-all)
			std::int32_t playerIdx = player->_playerIndex;
			return (std::uint8_t)(playerIdx >= 0 && playerIdx < UINT8_MAX ? playerIdx : 0);
		}

		std::uint8_t teamCount = GetTeamCount();
		std::uint8_t smallest = FindSmallestTeam(player);
		if (requested >= teamCount) {
			// No (valid) preference - balance the player into the smallest team
			return smallest;
		}
		if (!serverConfig.AutoBalanceTeams) {
			// Balancing is disabled, honor the requested team unconditionally
			return requested;
		}

		// Honor the requested team only if joining it doesn't break the size limit
		std::int32_t counts[MaxTeamCount] = {};
		for (auto* other : _players) {
			if (other == player || other->_playerType == PlayerType::Spectate) {
				continue;
			}
			std::uint8_t team = static_cast<MpPlayer*>(other)->GetPeerDescriptor()->Team;
			if (team < teamCount) {
				counts[team]++;
			}
		}
		std::int32_t minCount = INT32_MAX;
		for (std::uint8_t team = 0; team < teamCount; team++) {
			if (counts[team] < minCount) {
				minCount = counts[team];
			}
		}
		if (counts[requested] - minCount < (std::int32_t)serverConfig.MaxTeamSizeDiff) {
			return requested;
		}
		return smallest;
	}

	bool MpLevelHandler::ChangePlayerTeam(MpPlayer* player, std::uint8_t requestedTeam, bool fromAdmin)
	{
		if (!_isServer) {
			return false;
		}

		auto& serverConfig = _networkManager->GetServerConfiguration();
		if (!IsTeamGameMode(serverConfig.GameMode)) {
			return false;
		}

		auto peerDesc = player->GetPeerDescriptor();
		std::uint8_t teamCount = GetTeamCount();
		std::uint8_t newTeam;

		if (fromAdmin) {
			if (requestedTeam >= teamCount) {
				return false;
			}
			peerDesc->PreferredTeam = requestedTeam;
			peerDesc->TeamLocked = true;
			newTeam = requestedTeam;
		} else {
			if (!serverConfig.AllowTeamSelection || peerDesc->TeamLocked) {
				return false;
			}
			if (peerDesc->TeamSwitchCooldown > 0.0f) {
				return false;
			}
			if (requestedTeam != NoPreferredTeam && requestedTeam >= teamCount) {
				return false;
			}
			peerDesc->PreferredTeam = requestedTeam;
			newTeam = ResolveTeam(player, requestedTeam);
			// If the player explicitly requested a specific (full) team but balancing moved them elsewhere, reject
			if (requestedTeam != NoPreferredTeam && newTeam != requestedTeam) {
				return false;
			}
		}

		if (newTeam == peerDesc->Team) {
			// Already on the requested team, nothing to do (still counts as success)
			return true;
		}

		peerDesc->Team = newTeam;
		peerDesc->TeamSwitchCooldown = TeamSwitchCooldownFrames;

		BroadcastPlayerTeam(player);
		RespawnOnNewTeam(player);
		return true;
	}

	void MpLevelHandler::RespawnOnNewTeam(MpPlayer* player)
	{
		if (_levelState != LevelState::Running) {
			return;
		}

		auto peerDesc = player->GetPeerDescriptor();
		Vector2f spawnPos = GetSpawnPoint(peerDesc->PreferredPlayerType, peerDesc->Team);
		player->_checkpointPos = spawnPos;

		if (peerDesc->IsSpectating != SpectateMode::None) {
			player->WarpToPosition(spawnPos, WarpFlags::Fast);
		} else if (player->_health <= 0) {
			// Dead player: bring them back at the new team's spawn point
			player->Respawn(spawnPos);

			if (peerDesc->RemotePeer) {
				SendPlayerRespawn(*peerDesc, spawnPos, false);
			}
		} else {
			// Measured in JJ2+: the player dies without it being counted and respawns on the new team
			if (_gameMode != nullptr) {
				_gameMode->OnPlayerTeamChanged(*this, player);
			}
			_silentKill = true;
			KillPlayer(player);
			_silentKill = false;

			if (player->_health > 0) {
				// The kill was refused (e.g. a respawn is still pending), so it's only moved
				player->WarpToPosition(spawnPos, WarpFlags::Fast);
			}
		}
	}

	void MpLevelHandler::RebalanceTeams(bool force)
	{
		if (!_isServer) {
			return;
		}

		auto& serverConfig = _networkManager->GetServerConfiguration();
		if (!IsTeamGameMode(serverConfig.GameMode)) {
			return;
		}
		if (!serverConfig.AutoBalanceTeams && !force) {
			return;
		}

		std::uint8_t teamCount = GetTeamCount();
		bool anyChanged = false;
		// Those who are out until the next round or finished the race still belong to their team
		auto isOut = [this](Actors::Player* player) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			return (_levelState == LevelState::Running && (IsPlayerEliminated(mpPlayer) || mpPlayer->GetPeerDescriptor()->RaceFinishOrder != 0));
		};

		// Each iteration moves one player from the largest team to the smallest; this always reduces the spread,
		// so the loop terminates. The safety counter is just a hard backstop.
		for (std::int32_t safety = 0; safety < 64; safety++) {
			std::int32_t counts[MaxTeamCount] = {};
			for (auto* player : _players) {
				if (player->_playerType == PlayerType::Spectate && !isOut(player)) {
					continue;
				}
				std::uint8_t team = static_cast<MpPlayer*>(player)->GetPeerDescriptor()->Team;
				if (team < teamCount) {
					counts[team]++;
				}
			}

			std::uint8_t largestTeam = 0, smallestTeam = 0;
			for (std::uint8_t team = 1; team < teamCount; team++) {
				if (counts[team] > counts[largestTeam]) {
					largestTeam = team;
				}
				if (counts[team] < counts[smallestTeam]) {
					smallestTeam = team;
				}
			}

			if (counts[largestTeam] - counts[smallestTeam] <= (std::int32_t)serverConfig.MaxTeamSizeDiff) {
				break;
			}

			// Move the lowest-scoring eligible player from the largest team to keep the disruption minimal.
			// Locked players are never auto-moved.
			MpPlayer* victim = nullptr;
			std::uint32_t victimScore = UINT32_MAX;
			for (auto* player : _players) {
				if (player->_playerType == PlayerType::Spectate || isOut(player)) {
					continue;
				}
				auto* mpPlayer = static_cast<MpPlayer*>(player);
				auto peerDesc = mpPlayer->GetPeerDescriptor();
				if (peerDesc->Team != largestTeam || peerDesc->TeamLocked) {
					continue;
				}
				std::uint32_t score = peerDesc->Kills + peerDesc->Laps + peerDesc->TreasureCollected;
				if (score < victimScore) {
					victimScore = score;
					victim = mpPlayer;
				}
			}

			if (victim == nullptr) {
				// No eligible player to move (e.g., all locked); give up to avoid an infinite loop
				break;
			}

			auto peerDesc = victim->GetPeerDescriptor();
			peerDesc->Team = smallestTeam;
			peerDesc->TeamSwitchCooldown = TeamSwitchCooldownFrames;
			BroadcastPlayerTeam(victim);
			RespawnOnNewTeam(victim);

			anyChanged = true;
		}

		if (anyChanged) {
			ShowAlertToAllPlayers(ServerMessage(ServerMessageType::TeamsRebalanced));
		}
	}

	void MpLevelHandler::BroadcastPlayerTeam(MpPlayer* player)
	{
		if (!_isServer) {
			return;
		}

		auto peerDesc = player->GetPeerDescriptor();

		// Recolor the player for the host's own view (team coloring resolves the new team via GetEffectiveFurColor;
		// no-op when disabled or on a headless server)
		player->RefreshColorPalette();

		if (_isLocalSession) {
			// The recolor above is all a local session needs - there is nobody to notify
			return;
		}

		// The team trigger of the level follows the team
		if (peerDesc->RemotePeer && peerDesc->LevelState >= PeerLevelState::LevelSynchronized) {
			SendSpecialTriggersToPeer(peerDesc->RemotePeer);
		}

		MemoryStream packet(8);
		packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Team);
		packet.WriteVariableUint32(player->_playerIndex);
		packet.WriteValue<std::uint8_t>(peerDesc->Team);

		_networkManager->SendTo([this](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
	}

	std::uint32_t MpLevelHandler::ColorizeFurForTeam(std::uint32_t furColor, std::uint8_t team, std::uint8_t modeFlags) const
	{
		// A role in the game mode (e.g. a zombie) wins over the team color
		if (_gameMode != nullptr) {
			std::uint32_t forcedColor = _gameMode->GetForcedFurColor(modeFlags);
			if (forcedColor != 0) {
				return forcedColor;
			}
		}

		// In team modes with team coloring enabled, force the primary fur color section to the team color. Kept
		// consistent on server and clients - both have the synced ColorizePlayersByTeam flag and team ids.
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.ColorizePlayersByTeam && IsTeamGameMode(serverConfig.GameMode)) {
			return ApplyTeamFurColor(furColor, team);
		}
		return furColor;
	}

	void MpLevelHandler::RecolorRemoteActor(std::uint32_t actorId, std::uint32_t furColor, std::uint8_t team, std::uint8_t modeFlags)
	{
		// (Re)applies the effective (team-aware) fur color to a remote player actor if it currently exists. Looks the
		// actor up under the lock, then recolors after releasing it - SetPlayerColor reloads metadata (file I/O),
		// which must not run while holding the spinlock.
		std::uint32_t effectiveColor = ColorizeFurForTeam(furColor, team, modeFlags);
		std::shared_ptr<Actors::ActorBase> actor;
		{
			std::unique_lock lock(_lock);
			auto it = _remoteActors.find(actorId);
			if (it != _remoteActors.end()) {
				actor = it->second;
			}
		}
		if (auto* remoteActor = runtime_cast<Actors::Multiplayer::RemoteActor>(actor.get())) {
			remoteActor->SetPlayerColor(effectiveColor);
		}
	}

	std::uint32_t MpLevelHandler::GetTeamScore(std::uint8_t team)
	{
		std::uint32_t score = GetTeamScoreOfMode(team);
		return (team < MaxTeamCount && _teamScoreChanges[team] != 0
			? std::uint32_t(std::clamp<std::int64_t>(std::int64_t(score) + _teamScoreChanges[team], 0, INT32_MAX)) : score);
	}

#if defined(WITH_ANGELSCRIPT)
	bool MpLevelHandler::ProcessScriptCommand(StringView command, StringView argument)
	{
		if (!_isServer || _isLocalSession) {
			// The same script runs on the server too
			return false;
		}

		auto& serverConfig = _networkManager->GetServerConfiguration();
		auto parts = argument.partition(' ');
		StringView target = parts[0];
		StringView value = parts[2].trimmed();
		auto parseNumber = [](StringView text, std::int32_t& number) {
			String str = text;
			char* end = nullptr;
			long result = std::strtol(str.data(), &end, 10);
			number = std::int32_t(std::clamp<long>(result, INT32_MIN, INT32_MAX));
			return (end != str.data());
		};
		auto findPlayer = [&]() -> std::shared_ptr<PeerDescriptor> {
			// The number of the player, from 1 as JJ2+ lists them
			std::int32_t number;
			if (parseNumber(target, number) && number > 0) {
				for (auto* player : _players) {
					if (_scripts->GetScriptPlayerID(player) == number - 1) {
						return static_cast<MpPlayer*>(player)->GetPeerDescriptor();
					}
				}
			}
			return nullptr;
		};
		auto parseTeam = [](StringView name) -> std::int32_t {
			static constexpr StringView Names[] = { "blue"_s, "red"_s, "green"_s, "yellow"_s };
			for (std::size_t i = 0; i < arraySize(Names); i++) {
				if (name == Names[i]) {
					return std::int32_t(i);
				}
			}
			return -1;
		};

		static constexpr struct {
			StringView Name;
			MpGameMode Mode;
		} GameModes[] = {
			{ "battle"_s, MpGameMode::Battle },
			{ "tb"_s, MpGameMode::TeamBattle },
			{ "race"_s, MpGameMode::Race },
			{ "treasure"_s, MpGameMode::TreasureHunt },
			{ "ctf"_s, MpGameMode::CaptureTheFlag },
			{ "coop"_s, MpGameMode::Cooperation },
			{ "rt"_s, MpGameMode::RoastTag },
			{ "lrs"_s, MpGameMode::LastRabbitStanding },
			{ "xlrs"_s, MpGameMode::ExtendedLastRabbitStanding },
			{ "pest"_s, MpGameMode::Pestilence },
			{ "tlrs"_s, MpGameMode::TeamLastRabbitStanding },
			{ "jb"_s, MpGameMode::Jailbreak },
			{ "dctf"_s, MpGameMode::DeathCaptureTheFlag },
			{ "fr"_s, MpGameMode::FlagRun },
			{ "dom"_s, MpGameMode::Domination },
			{ "hh"_s, MpGameMode::HeadHunters }
		};
		for (const auto& gameMode : GameModes) {
			if (gameMode.Name == (command == "gamemode"_s ? StringView(target) : command)) {
				// Mostly asked for when the level is loaded, a script that keeps asking for another one would never let it start
				constexpr std::uint32_t MaxModeChanges = 3;
				if (serverConfig.GameMode != gameMode.Mode) {
					if (_scriptModeChanges++ >= MaxModeChanges) {
						LOGW("The script tried to change the game mode too many times");
						return true;
					}
					InvokeAsync([this, mode = gameMode.Mode]() {
						if (mode == MpGameMode::Cooperation || GetGameMode() == MpGameMode::Cooperation) {
							// The level has other objects and players have lives there
							_networkManager->GetServerConfiguration().GameMode = mode;
							RestartRound({});
						} else {
							SetGameMode(mode);
						}
					});
				}
				return true;
			}
		}

		if (command.hasSuffix("score"_s)) {
			if (command == "maxscore"_s) {
				std::int32_t number;
				if (parseNumber(argument, number) && number > 0) {
					serverConfig.TotalKills = std::uint32_t(number);
					SynchronizeGameMode();
				}
				return true;
			}
			std::int32_t team = parseTeam(command.exceptSuffix("score"_s));
			if (team < 0) {
				return false;
			}
			std::int32_t number;
			if (IsTeamGameMode(serverConfig.GameMode) && team < GetTeamCount() && parseNumber(argument, number) && number >= 0) {
				// The round ends as if the team scored by itself, see CheckGameEnds()
				_teamScoreChanges[team] = std::int64_t(number) - std::int64_t(GetTeamScoreOfMode(std::uint8_t(team)));
				_scoreCheckPending = true;
			}
			return true;
		} else if (command == "k"_s || command == "kill"_s) {
			SmallVector<std::shared_ptr<PeerDescriptor>, 0> targets;
			if (target == "all"_s) {
				for (auto* player : _players) {
					targets.push_back(static_cast<MpPlayer*>(player)->GetPeerDescriptor());
				}
			} else if (auto peerDesc = findPlayer()) {
				targets.push_back(peerDesc);
			}
			for (auto& peerDesc : targets) {
				if (peerDesc->IsSpectating == SpectateMode::None) {
					KillPlayer(*peerDesc);
				}
			}
			return true;
		} else if (command == "forcespectate"_s) {
			auto peerDesc = findPlayer();
			if (peerDesc != nullptr) {
				// The player is replaced, the script would still hold it
				bool isForced = (value != "off"_s);
				InvokeAsync([this, peerDesc, isForced]() {
					bool isForcedNow = ((peerDesc->IsSpectating & SpectateMode::Mask) == SpectateMode::Forced);
					if (peerDesc->Player != nullptr && isForced != isForcedNow) {
						SetPlayerSpectateMode(peerDesc->Player, isForced ? SpectateMode::Forced : SpectateMode::None);
					}
				});
			}
			return true;
		} else if (command == "swap"_s) {
			auto peerDesc = findPlayer();
			std::int32_t team = parseTeam(value);
			if (peerDesc != nullptr && team >= 0) {
				MovePlayerToTeam(*peerDesc, std::uint8_t(team));
			}
			return true;
		} else if (command == "stop"_s) {
			if (_levelState == LevelState::Running) {
				InvokeAsync([this]() {
					if (_levelState == LevelState::Running) {
						EndGame((MpPlayer*)nullptr);
					}
				});
			}
			return true;
		} else if (command == "r"_s) {
			// A script that restarts a level to have it in a mode it can't have here would do so forever
			constexpr float MinFrames = 5.0f * FrameTimer::FramesPerSecond;
			if (_elapsedFrames < MinFrames) {
				LOGW("The script tried to restart the level too early");
			} else {
				InvokeAsync([this]() {
					RestartRound({});
				});
			}
			return true;
		}
		return false;
	}

	bool MpLevelHandler::ApplyTeamBaseOfScript(std::uint8_t team, Vector2f& pos, Actors::ActorBase* baseActor, Actors::ActorBase* flagActor, bool isFlagAtBase)
	{
		Vector2f offset;
		bool isHidden;
		if (_scripts == nullptr || !_scripts->GetTeamBase(team, !isFlagAtBase, offset, isHidden)) {
			return false;
		}
		pos += offset;
		if (baseActor != nullptr) {
			baseActor->_renderer.SetDrawEnabled(!isHidden);
			baseActor->MoveInstantly(pos, Actors::MoveType::Absolute | Actors::MoveType::Force);
		}
		if (flagActor != nullptr && isFlagAtBase) {
			flagActor->_renderer.SetDrawEnabled(!isHidden);
			flagActor->MoveInstantly(pos, Actors::MoveType::Absolute | Actors::MoveType::Force);
		} else if (flagActor != nullptr && _isServer) {
			flagActor->_renderer.SetDrawEnabled(true);
		}
		return (isHidden && _scripts->IsTeamBaseReplaced(team));
	}
#endif

	std::uint32_t MpLevelHandler::GetTeamScoreOfMode(std::uint8_t team)
	{
		std::uint32_t modeScore;
		if (_gameMode != nullptr && _gameMode->TryGetTeamScore(*this, team, modeScore)) {
			return modeScore;
		}

		auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.GameMode == MpGameMode::CaptureTheFlag) {
			return (team < MaxTeamCount ? _ctfCaptures[team] : 0);
		}
		if (serverConfig.GameMode == MpGameMode::DeathCaptureTheFlag) {
			// Every roast is worth a point too
			return (team < MaxTeamCount ? _ctfCaptures[team] + _teamKills[team] : 0);
		}
		if (serverConfig.GameMode == MpGameMode::TeamBattle) {
			// Kills are accumulated per team at kill time, so a player switching teams cannot transfer their score
			return (team < MaxTeamCount ? _teamKills[team] : 0);
		}

		std::uint32_t total = 0;
		for (auto* player : _players) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();
			// Players that completed a team race are moved to spectate mode, but their laps still count for the team
			if (peerDesc->Team != team ||
				(peerDesc->IsSpectating != SpectateMode::None && peerDesc->RaceFinishOrder == 0)) {
				continue;
			}
			switch (serverConfig.GameMode) {
				case MpGameMode::TeamRace: total += peerDesc->Laps; break;
				case MpGameMode::TeamTreasureHunt: total += peerDesc->TreasureCollected; break;
				default: total += peerDesc->Kills; break;
			}
		}
		return total;
	}

	void MpLevelHandler::SyncTeamScores()
	{
		if DEATH_UNLIKELY(!_isServer) {
			return;
		}

		auto& serverConfig = _networkManager->GetServerConfiguration();
		if (!IsTeamGameMode(serverConfig.GameMode)) {
			return;
		}

		std::uint8_t teamCount = GetTeamCount();
		_teamScores.resize_for_overwrite(teamCount);
		_teamExtras.resize_for_overwrite(teamCount);
		for (std::uint8_t team = 0; team < teamCount; team++) {
			_teamScores[team] = GetTeamScore(team);
			std::uint32_t extra;
			_teamExtras[team] = (_gameMode != nullptr && _gameMode->TryGetTeamExtra(*this, team, extra) ? (std::int32_t)extra : -1);
		}

		bool isCtf = UsesCtfFlags(serverConfig.GameMode);
		if (isCtf) {
			// Keep the local mirror in sync for the HUD (the host reads _ctfFlagStates[].State the same as clients).
			// The host doesn't use the FlagActor/BaseActor pointers here - it renders its own _ctfFlags actors.
			// resize() (not resize_for_overwrite) because CtfClientFlag holds shared_ptr members that must be inited.
			if ((std::uint8_t)_ctfFlagStates.size() != teamCount) {
				_ctfFlagStates.resize(teamCount);
			}
			for (std::uint8_t team = 0; team < teamCount; team++) {
				CtfFlag* flag = nullptr;
				for (auto& f : _ctfFlags) {
					if (f.Team == team) {
						flag = &f;
						break;
					}
				}

				_ctfFlagStates[team].State = (flag != nullptr ? (std::uint8_t)flag->State : (std::uint8_t)CtfFlagState::AtBase);
				_ctfFlagStates[team].BasePos = (flag != nullptr ? flag->BasePos : Vector2f::Zero);
				_ctfFlagStates[team].CarrierActorId = (flag != nullptr && flag->State == CtfFlagState::Carried ? flag->CarrierPlayerIndex : 0);
			}
		}

		if (_isLocalSession) {
			// The mirrors above are what the local HUD reads - there is nobody to send them to
			return;
		}

		MemoryStream packet(2 + teamCount * 16);
		packet.WriteValue<std::uint8_t>(teamCount);
		for (std::uint8_t team = 0; team < teamCount; team++) {
			packet.WriteVariableUint32(_teamScores[team]);
		}
		// In Capture The Flag also send each team's flag state (home/taken), its base position and the carrier id, so
		// clients can render the flag/base as local actors driven by this state (rather than relying on actor remoting)
		packet.WriteValue<std::uint8_t>(isCtf ? 1 : 0);
		if (isCtf) {
			for (std::uint8_t team = 0; team < teamCount; team++) {
				const auto& flagState = _ctfFlagStates[team];
				packet.WriteValue<std::uint8_t>(flagState.State);
				packet.WriteVariableInt32((std::int32_t)flagState.BasePos.X);
				packet.WriteVariableInt32((std::int32_t)flagState.BasePos.Y);
				packet.WriteVariableUint32(flagState.CarrierActorId);
			}
		}
		for (std::uint8_t team = 0; team < teamCount; team++) {
			packet.WriteVariableInt32(_teamExtras[team]);
		}

		_networkManager->SendTo([this](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::SyncTeamScores, packet);
	}

	void MpLevelHandler::BuildCtfBases()
	{
		// Remove any flag/base actors from a previous build / game mode before rebuilding
		for (auto& flag : _ctfFlags) {
			if (flag.Actor != nullptr) {
				flag.Actor->SetState(Actors::ActorState::IsDestroyed, true);
			}
			if (flag.BaseActor != nullptr) {
				flag.BaseActor->SetState(Actors::ActorState::IsDestroyed, true);
			}
		}
		_ctfFlags.clear();
		std::memset(_ctfCaptures, 0, sizeof(_ctfCaptures));

		auto& serverConfig = _networkManager->GetServerConfiguration();
		if (!UsesCtfFlags(serverConfig.GameMode)) {
			return;
		}

		std::uint8_t teamCount = GetTeamCount();
		Vector2f bases[MaxTeamCount];
		ResolveTeamBases(bases);

		for (std::uint8_t team = 0; team < teamCount; team++) {
			Vector2f pos = bases[team];

			CtfFlag flag = {};
			flag.Team = team;
			flag.BasePos = pos;
			flag.State = CtfFlagState::AtBase;
			flag.CarrierPlayerIndex = UINT32_MAX;

			std::uint8_t actorParams[1] = { team };

			// The flag/base are visualized locally on each side (host here, clients via UpdateCtfClient) driven by
			// synced state, so they are NOT remoted as actors - that proved unreliable (id reuse showed the wrong
			// sprite). Suppress remoting so these stay server-local for the host's own view.
			_suppressRemoting = true;

			// Static home-base structure (drawn behind the flag)
			auto baseActor = std::make_shared<Actors::Multiplayer::CtfBase>();
			baseActor->OnActivated(Actors::ActorActivationDetails(this,
				Vector3i((std::int32_t)pos.X, (std::int32_t)pos.Y, MainPlaneZ - 40), actorParams));
			flag.BaseActor = baseActor;
			AddActor(baseActor);

			// Carryable flag (drawn in front of the base; the server moves it to follow its carrier)
			auto flagActor = std::make_shared<Actors::Multiplayer::Flag>();
			flagActor->OnActivated(Actors::ActorActivationDetails(this,
				Vector3i((std::int32_t)pos.X, (std::int32_t)pos.Y, MainPlaneZ - 30), actorParams));
			flag.Actor = flagActor;
			AddActor(flagActor);

			_suppressRemoting = false;

			_ctfFlags.push_back(Death::move(flag));
		}

		// Push the new flag/base positions and state to clients right away so they can place their local visuals
		SyncTeamScores();
	}

	void MpLevelHandler::UpdateCtf(float timeMult)
	{
		if DEATH_UNLIKELY(!_isServer || _ctfFlags.empty() || _levelState != LevelState::Running) {
			return;
		}

		const auto& serverConfig = _networkManager->GetServerConfiguration();
		for (auto& flag : _ctfFlags) {
			flag.TouchPos = flag.BasePos;
#if defined(WITH_ANGELSCRIPT)
			flag.IsReplaced = ApplyTeamBaseOfScript(flag.Team, flag.TouchPos, flag.BaseActor.get(), flag.Actor.get(), flag.State == CtfFlagState::AtBase);
#endif
		}
		bool stateChanged = false;
		bool isDeathCtf = (serverConfig.GameMode == MpGameMode::DeathCaptureTheFlag);
		float pickupCooldown = serverConfig.FlagPickupCooldownSecs * FrameTimer::FramesPerSecond;
		bool killEveryone = false;
		std::uint8_t scoringTeam = 0;

		// Resolve the carrier actor for each carried flag and make the flag follow it. As measured in JJ2+, once the
		// carrier is gone (roasted, disconnected, spectating or in another team), the flag is back on its base at once.
		for (auto& flag : _ctfFlags) {
			if (flag.State != CtfFlagState::Carried) {
				continue;
			}

			MpPlayer* carrier = nullptr;
			for (auto* player : _players) {
				auto* mpPlayer = static_cast<MpPlayer*>(player);
				auto peerDesc = mpPlayer->GetPeerDescriptor();
				if (mpPlayer->_playerIndex == flag.CarrierPlayerIndex && peerDesc->Team == flag.CarrierTeam &&
					peerDesc->IsSpectating == SpectateMode::None && mpPlayer->_health > 0) {
					carrier = mpPlayer;
					break;
				}
			}

			if (carrier != nullptr) {
				if (flag.Actor != nullptr) {
					flag.Actor->MoveInstantly(carrier->_pos - Vector2f(0.0f, 20.0f), Actors::MoveType::Absolute | Actors::MoveType::Force);
				}
				for (const auto& ownFlag : _ctfFlags) {
					flag.HasLeftBase |= (ownFlag.Team == flag.CarrierTeam && (carrier->_pos - ownFlag.TouchPos).Length() > CtfTouchRadius);
				}
			} else {
				ReturnCtfFlag(flag);
				ShowAlertToAllPlayers(ServerMessage(ServerMessageType::CtfFlagReturned, ServerMessageTeam{flag.Team}));
				stateChanged = true;
			}
		}

		// Pickups of an enemy flag on touch
		for (auto* player : _players) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();
			if (peerDesc->IsSpectating != SpectateMode::None || mpPlayer->_health <= 0) {
				continue;
			}

			// No flag for a while after (re)spawning
			if (_elapsedFrames - peerDesc->SpawnedFrames < pickupCooldown) {
				continue;
			}

			for (auto& flag : _ctfFlags) {
				if (flag.State == CtfFlagState::Carried || flag.Team == peerDesc->Team || flag.IsReplaced ||
					(mpPlayer->_pos - flag.TouchPos).Length() > CtfTouchRadius) {
					continue;
				}

				flag.State = CtfFlagState::Carried;
				flag.CarrierPlayerIndex = mpPlayer->_playerIndex;
				flag.CarrierTeam = peerDesc->Team;
				flag.HasLeftBase = false;
				ShowAlertToAllPlayers(ServerMessage(ServerMessageType::CtfFlagTaken, peerDesc->PlayerName, ServerMessageTeam{flag.Team}));
				stateChanged = true;
			}
		}

		// Captures: a player carrying an enemy flag reaches their own base while their own flag is home
		for (auto& flag : _ctfFlags) {
			if (flag.State != CtfFlagState::Carried) {
				continue;
			}

			MpPlayer* carrier = nullptr;
			for (auto* player : _players) {
				auto* mpPlayer = static_cast<MpPlayer*>(player);
				if (mpPlayer->_playerIndex == flag.CarrierPlayerIndex) {
					carrier = mpPlayer;
					break;
				}
			}
			if (carrier == nullptr) {
				continue;
			}

			std::uint8_t carrierTeam = carrier->GetPeerDescriptor()->Team;
			CtfFlag* ownFlag = nullptr;
			for (auto& f : _ctfFlags) {
				if (f.Team == carrierTeam) {
					ownFlag = &f;
					break;
				}
			}
			if (ownFlag == nullptr || ownFlag->State != CtfFlagState::AtBase || ownFlag->IsReplaced) {
				continue;
			}

			if (flag.HasLeftBase && (carrier->_pos - ownFlag->TouchPos).Length() <= CtfTouchRadius) {
				if (carrierTeam < MaxTeamCount) {
					if (isDeathCtf) {
						// A capture is worth a point plus one for every enemy, and then everyone dies
						std::uint32_t enemyCount = 0;
						for (auto* player : _players) {
							auto otherDesc = static_cast<MpPlayer*>(player)->GetPeerDescriptor();
							if (otherDesc->IsSpectating == SpectateMode::None && otherDesc->Team != carrierTeam) {
								enemyCount++;
							}
						}
						_ctfCaptures[carrierTeam] += 1 + enemyCount;
						killEveryone = true;
						scoringTeam = carrierTeam;
					} else {
						_ctfCaptures[carrierTeam]++;
					}
				}

				ReturnCtfFlag(flag);

				ShowAlertToAllPlayers(ServerMessage(ServerMessageType::CtfFlagCaptured, ServerMessageTeam{carrierTeam}, ServerMessageTeam{flag.Team}));

				if (auto webhook = _networkManager->GetWebhook()) {
					// The capture target reuses TotalKills
					webhook->OnFlagCaptured(carrier->GetPeerDescriptor()->PlayerName, GetTeamName(carrierTeam), GetTeamName(flag.Team),
						(carrierTeam < MaxTeamCount ? _ctfCaptures[carrierTeam] : 0), serverConfig.TotalKills);
				}

				stateChanged = true;
				CheckGameEnds();
			}
		}

		if (killEveryone && _levelState == LevelState::Running) {
			SmallVector<Actors::Player*, 0> toKill;
			for (auto* player : _players) {
				auto otherDesc = static_cast<MpPlayer*>(player)->GetPeerDescriptor();
				// Without ResetAllTeams, only the enemies of the scoring team die
				if (player->_health > 0 && otherDesc->IsSpectating == SpectateMode::None &&
					(serverConfig.ResetAllTeams || otherDesc->Team != scoringTeam)) {
					toKill.push_back(player);
				}
			}
			// Nobody died by own fault
			_silentKill = true;
			for (auto* player : toKill) {
				KillPlayer(player);
			}
			_silentKill = false;
		}

		if (stateChanged) {
			SyncTeamScores();
		}
	}

	void MpLevelHandler::ActivateDifficultyEvents(MpGameMode gameMode)
	{
		// As measured in JJ2+, only Cooperation leaves out the events of the other difficulties
		if (gameMode != MpGameMode::Cooperation && gameMode != MpGameMode::Unknown && _eventMap != nullptr && _tileMap != nullptr) {
			_eventMap->ActivateSkippedDifficultyEvents(*_tileMap);
		}
	}

	void MpLevelHandler::ClearGameModeObjects()
	{
		for (auto& visual : _gameModeObjectVisuals) {
			if (visual.Actor != nullptr) {
				visual.Actor->SetState(Actors::ActorState::IsDestroyed, true);
			}
		}
		_gameModeObjectVisuals.clear();

		if (_isServer) {
			bool hadObjects = !_gameModeObjects.empty();
			_gameModeObjects.clear();
			if (hadObjects) {
				SyncGameModeObjects();
			}
		}
	}

	void MpLevelHandler::UpdateGameModeObjectVisuals()
	{
		if (ContentResolver::Get().IsHeadless()) {
			// A dedicated server shows nothing
			return;
		}

		// Actors of objects that are gone, or that changed their type
		for (std::size_t i = 0; i < _gameModeObjectVisuals.size(); ) {
			auto& visual = _gameModeObjectVisuals[i];
			bool found = false;
			for (const auto& obj : _gameModeObjects) {
				if (obj.Id == visual.Id && obj.Type == visual.Type) {
					found = true;
					break;
				}
			}
			if (!found) {
				if (visual.Actor != nullptr) {
					visual.Actor->SetState(Actors::ActorState::IsDestroyed, true);
				}
				_gameModeObjectVisuals.eraseUnordered(i);
			} else {
				i++;
			}
		}

		for (const auto& obj : _gameModeObjects) {
			GameModeObjectVisual* visual = nullptr;
			for (auto& v : _gameModeObjectVisuals) {
				if (v.Id == obj.Id) {
					visual = &v;
					break;
				}
			}

			GameModeObjectActor::Visual kind;
			std::int32_t z;
			switch (obj.Type) {
				case GameModeObjectType::Jail:
				case GameModeObjectType::Base: kind = GameModeObjectActor::Visual::Jail; z = MainPlaneZ - 40; break;
				case GameModeObjectType::Flag: kind = GameModeObjectActor::Visual::Flag; z = MainPlaneZ - 30; break;
				case GameModeObjectType::ControlPoint: kind = GameModeObjectActor::Visual::ControlPoint; z = MainPlaneZ - 30; break;
				default: continue;
			}

			if (visual == nullptr) {
				// Not remoted, every side shows its own copy driven by the synchronized state
				auto actor = std::make_shared<GameModeObjectActor>();
				std::uint8_t params[2] = { (std::uint8_t)kind, obj.Team };
				actor->OnActivated(Actors::ActorActivationDetails(this,
					Vector3i((std::int32_t)obj.Pos.X, (std::int32_t)obj.Pos.Y, z), params));
				bool prevSuppressRemoting = _suppressRemoting;
				_suppressRemoting = true;
				AddActor(actor);
				_suppressRemoting = prevSuppressRemoting;

				LOGD("Game mode object {} of type {} shown at [{}, {}]", obj.Id, (std::int32_t)obj.Type, obj.Pos.X, obj.Pos.Y);

				auto& v = _gameModeObjectVisuals.emplace_back();
				v.Id = obj.Id;
				v.Type = obj.Type;
				v.Actor = Death::move(actor);
				visual = &v;
			}

			// A carried flag follows its carrier
			Vector2f pos = obj.Pos;
			if (obj.Type == GameModeObjectType::Flag && obj.CarrierPlayerIndex != UINT32_MAX) {
				Actors::ActorBase* carrier = nullptr;
				std::shared_ptr<Actors::ActorBase> remoteCarrier;
				if (_isServer) {
					carrier = FindPlayerByIndex(obj.CarrierPlayerIndex);
				} else if (obj.CarrierPlayerIndex == _lastSpawnedActorId) {
					carrier = (!_players.empty() ? _players[0] : nullptr);
				} else {
					std::unique_lock lock(_lock);
					auto it = _remoteActors.find(obj.CarrierPlayerIndex);
					if (it != _remoteActors.end()) {
						remoteCarrier = it->second;
						carrier = remoteCarrier.get();
					}
				}
				if (carrier != nullptr) {
					pos = carrier->GetPos() - Vector2f(0.0f, 20.0f);
				}
			}

			static_cast<GameModeObjectActor*>(visual->Actor.get())->SetVisual(kind, obj.Team, obj.Progress / 255.0f, obj.Direction < 0);
			visual->Actor->MoveInstantly(pos, Actors::MoveType::Absolute | Actors::MoveType::Force);
		}
	}

	void MpLevelHandler::UpdateCtfClient()
	{
		// Client-only: the flag/base are rendered as client-local actors (not remoted), created on demand and
		// positioned each frame from the synced state. The carried flag follows its carrier's already-smoothed/
		// predicted position, so it never lags or jitters relative to the player.
		if DEATH_UNLIKELY(_isServer || _ctfFlagStates.empty()) {
			return;
		}

		for (std::uint8_t team = 0; team < (std::uint8_t)_ctfFlagStates.size(); team++) {
			auto& info = _ctfFlagStates[team];

			// The server sends zeroed positions until it has actually built the flags (at round start); don't
			// create the local visuals until a real base position is known
			if (info.BasePos == Vector2f::Zero) {
				continue;
			}

			// Lazily create the local base + flag actors for this team
			if (info.BaseActor == nullptr) {
				auto baseActor = std::make_shared<Actors::Multiplayer::CtfBase>();
				std::uint8_t params[1] = { team };
				baseActor->OnActivated(Actors::ActorActivationDetails(this,
					Vector3i((std::int32_t)info.BasePos.X, (std::int32_t)info.BasePos.Y, MainPlaneZ - 40), params));
				info.BaseActor = baseActor;
				AddActor(baseActor);
			}
			if (info.FlagActor == nullptr) {
				auto flagActor = std::make_shared<Actors::Multiplayer::Flag>();
				std::uint8_t params[1] = { team };
				flagActor->OnActivated(Actors::ActorActivationDetails(this,
					Vector3i((std::int32_t)info.BasePos.X, (std::int32_t)info.BasePos.Y, MainPlaneZ - 30), params));
				info.FlagActor = flagActor;
				AddActor(flagActor);
			}

			// Keep the base on its home position
			info.BaseActor->MoveInstantly(info.BasePos, Actors::MoveType::Absolute | Actors::MoveType::Force);

			// Position the flag according to its state, it's hidden with a carrier that isn't known here
			Vector2f flagPos = info.BasePos;
			bool found = true;
			if (info.State == (std::uint8_t)CtfFlagState::Carried) {
				found = false;
				if (info.CarrierActorId == _lastSpawnedActorId) {
					if (!_players.empty()) {
						flagPos = _players[0]->GetPos();
						found = true;
					}
				} else {
					std::shared_ptr<Actors::ActorBase> carrierActor;
					{
						std::unique_lock lock(_lock);
						auto it = _remoteActors.find(info.CarrierActorId);
						if (it != _remoteActors.end()) {
							carrierActor = it->second;
						}
					}
					if (carrierActor != nullptr) {
						flagPos = carrierActor->GetPos();
						found = true;
					}
				}
				if (found) {
					flagPos.Y -= 20.0f;	// Sit above the carrier's head like a banner
				}
			}

			info.FlagActor->_renderer.SetDrawEnabled(found);
			info.FlagActor->MoveInstantly(flagPos, Actors::MoveType::Absolute | Actors::MoveType::Force);
#if defined(WITH_ANGELSCRIPT)
			Vector2f basePos = info.BasePos;
			ApplyTeamBaseOfScript(team, basePos, info.BaseActor.get(), info.FlagActor.get(), info.State != (std::uint8_t)CtfFlagState::Carried);
#endif
		}
	}

	void MpLevelHandler::ReturnCtfFlag(CtfFlag& flag)
	{
		flag.State = CtfFlagState::AtBase;
		flag.CarrierPlayerIndex = UINT32_MAX;
		if (flag.Actor != nullptr) {
			flag.Actor->MoveInstantly(flag.BasePos, Actors::MoveType::Absolute | Actors::MoveType::Force);
		}
	}

	void MpLevelHandler::BuildScoreboard()
	{
		if (!_isServer) {
			return;
		}

		auto& serverConfig = _networkManager->GetServerConfiguration();
		MpGameMode gameMode = serverConfig.GameMode;

		_scoreboard.clear();

		IGameMode* columnMode = (_gameMode != nullptr && !_gameMode->GetScoreboardLabel().empty() ? _gameMode.get() : nullptr);
		auto getExtra = [gameMode, columnMode](const auto& peerDesc) -> std::uint32_t {
			if (columnMode != nullptr) {
				return columnMode->GetStateScore(*peerDesc);
			}
			switch (gameMode) {
				case MpGameMode::Race:
				case MpGameMode::TeamRace: return peerDesc->Laps;
				case MpGameMode::TreasureHunt:
				case MpGameMode::TeamTreasureHunt: return peerDesc->TreasureCollected;
				default: return 0;
			}
		};

		auto peers = _networkManager->GetPeers();
		std::uint32_t count = 0;
		for (auto& [peer, peerDesc] : peers) {
			if (peerDesc->Player == nullptr) {
				continue;
			}

			count++;

			PlayerScore score;
			score.Name = peerDesc->PlayerName;
			score.Team = peerDesc->Team;
			score.Kills = peerDesc->Kills;
			score.Deaths = peerDesc->Deaths;
			score.Points = peerDesc->Points;
			score.Extra = getExtra(peerDesc);
			score.PingMs = (peerDesc->RemotePeer ? (std::int32_t)_networkManager->GetRoundTripTimeMs(peerDesc->RemotePeer) : -1);
			score.IsLocal = !peerDesc->RemotePeer;
			_scoreboard.push_back(Death::move(score));
		}

		// Clients keep their own copy in sync from this packet; a local splitscreen session has none, so it stops
		// at the _scoreboard above (which is what the HUD renders on both sides)
		if (!_isLocalSession) {
			MemoryStream packet(8 + count * 24);
			packet.WriteVariableUint32(count);
			for (auto& [peer, peerDesc] : peers) {
				if (peerDesc->Player == nullptr) {
					continue;
				}

				packet.WriteVariableUint32(peerDesc->Player->_playerIndex);
				packet.WriteValue<std::uint8_t>(peerDesc->Team);
				packet.WriteVariableUint32(peerDesc->Kills);
				packet.WriteVariableUint32(peerDesc->Deaths);
				packet.WriteVariableUint32(peerDesc->Points);
				packet.WriteVariableUint32(getExtra(peerDesc));
				packet.WriteVariableInt32(peerDesc->RemotePeer ? (std::int32_t)_networkManager->GetRoundTripTimeMs(peerDesc->RemotePeer) : -1);
				packet.WriteVariableUint32((std::uint32_t)peerDesc->PlayerName.size());
				packet.Write(peerDesc->PlayerName.data(), (std::uint32_t)peerDesc->PlayerName.size());
			}

			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::SyncScoreboard, packet);
		}

		// Highest score first; sorted locally so the host renders the same order as clients (which sort on receipt)
		nCine::sort(_scoreboard.begin(), _scoreboard.end(), [](const PlayerScore& a, const PlayerScore& b) {
			return (a.Points != b.Points ? a.Points > b.Points : a.Kills > b.Kills);
		});
	}

	void MpLevelHandler::ShowAlertToAllPlayers(const ServerMessage& message)
	{
		ShowLevelText(FormatServerMessage(message));

		if (_isLocalSession) {
			// Every player of a local session already saw the text above
			return;
		}

		BroadcastServerMessage(ServerMessageDisplay::Alert, UI::MessageLevel::Info, message, [this](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState != PeerLevelState::Unknown);
		});
	}

	void MpLevelHandler::ShowAlertToPlayer(Actors::Player* player, StringView text)
	{
		auto peerDesc = static_cast<MpPlayer*>(player)->GetPeerDescriptor();
		if (!text.empty() && peerDesc != nullptr && peerDesc->RemotePeer) {
			BroadcastServerMessage(ServerMessageDisplay::Alert, UI::MessageLevel::Info, ServerMessage(ServerMessageType::Text, text), [&peerDesc](const Peer& peer) {
				return (peer == peerDesc->RemotePeer);
			});
		}
	}

	void MpLevelHandler::ShowAlertToAllPlayers(StringView text)
	{
		if (!text.empty()) {
			ShowAlertToAllPlayers(ServerMessage(ServerMessageType::Text, text));
		}
	}

	void MpLevelHandler::SetControllableToAllPlayers(bool enable)
	{
		_controllableExternal = enable;

		for (auto* player : _players) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			mpPlayer->_controllableExternal = enable;

			if (peerDesc->RemotePeer) {
				MemoryStream packet(6);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Controllable);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteValue<std::uint8_t>(enable ? 1 : 0);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::SendLevelStateToAllPlayers()
	{
		if (_isLocalSession) {
			// The level state is already authoritative for every local player
			return;
		}

		MemoryStream packet;
		InitializeLevelStatePacket(packet);
		_networkManager->SendTo([this](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelLoaded);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
	}

	void MpLevelHandler::ResetAllPlayerStats()
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();

		// A new round invalidates any retained reconnect state, so reconnecting players reset like everyone else
		_networkManager->ClearDisconnectedPeerStates();

		// Clear any overtime carried over from the previous round - the handler instance is reused across
		// same-level rounds, so stale overtime state would otherwise end the next round immediately
		_overtimeStarted = false;
		_overtimeTimeLeft = 0.0f;
		_modeOvertime = false;
		_overtimeScoreCap = 0;
		_raceFinishedCount = 0;
		_roundResults.clear();

		// Per-team kill accumulator (TeamBattle score) resets each round
		std::memset(_teamKills, 0, sizeof(_teamKills));
		std::memset(_teamScoreChanges, 0, sizeof(_teamScoreChanges));

		for (auto& [playerPeer, peerDesc] : _networkManager->GetPeers()) {
			peerDesc->PositionInRound = 0;
			peerDesc->Deaths = 0;
			peerDesc->Kills = 0;
			peerDesc->Laps = 0;
			// The time of the last completed lap, which a finisher of the previous round still holds - often from an
			// earlier level, whose time was far ahead of this one's
			peerDesc->LapsElapsedFrames = _elapsedFrames;
			peerDesc->TreasureCollected = 0;
			peerDesc->DeathElapsedFrames = FLT_MAX;
			peerDesc->RaceFinishOrder = 0;
			peerDesc->RaceFinishFrames = 0.0f;
			peerDesc->RaceProgress = 0.0f;
			peerDesc->ModeFlags = 0;
			peerDesc->ModePoints = 0;
			peerDesc->ModeCarried = 0;
			peerDesc->ModeLives = 0;
			peerDesc->ModeTimer = 0.0f;
			peerDesc->ModeParticipant = false;
			peerDesc->SpawnedFrames = _elapsedFrames;
			peerDesc->CarriedHealth = 0;
			peerDesc->RespawnCooldownFrames = 0.0f;

			if (peerDesc->Player) {
				peerDesc->Player->_inventory.Coins = 0;
				std::memset(peerDesc->Player->_inventory.Gems, 0, sizeof(peerDesc->Player->_inventory.Gems));
				std::memset(peerDesc->Player->_inventory.WeaponAmmo, 0, sizeof(peerDesc->Player->_inventory.WeaponAmmo));
				std::memset(peerDesc->Player->_inventoryCheckpoint.WeaponAmmo, 0, sizeof(peerDesc->Player->_inventoryCheckpoint.WeaponAmmo));

				peerDesc->Player->_inventoryCheckpoint.Coins = 0;
				std::memset(peerDesc->Player->_inventoryCheckpoint.Gems, 0, sizeof(peerDesc->Player->_inventoryCheckpoint.Gems));
				std::memset(peerDesc->Player->_inventory.WeaponUpgrades, 0, sizeof(peerDesc->Player->_inventory.WeaponUpgrades));
				std::memset(peerDesc->Player->_inventoryCheckpoint.WeaponUpgrades, 0, sizeof(peerDesc->Player->_inventoryCheckpoint.WeaponUpgrades));

				peerDesc->Player->_currentWeapon = WeaponType::Blaster;
				peerDesc->Player->ApplyLevelWeaponRules();
				// A spectator keeps its zero health, with any it would count as a living player
				if (peerDesc->Player->_playerType != PlayerType::Spectate) {
					ApplyInitialHealth(peerDesc->Player);
					static_cast<PlayerOnServer*>(peerDesc->Player)->_respawnHealth = 0;
				}

				if (peerDesc->RemotePeer) {
					// TODO: Send it also to peers without assigned player
					MemoryStream packet1(4);
					packet1.WriteVariableUint32(peerDesc->Player->_playerIndex);
					_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerResetProperties, packet1);

					MemoryStream packet2(9);
					packet2.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Health);
					packet2.WriteVariableUint32(peerDesc->Player->_playerIndex);
					packet2.WriteVariableInt32(peerDesc->Player->_health);
					_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet2);
				}
			}
		}

		// Revive forced spectators (previous winner, eliminated, or someone who joined mid-round) so they play the
		// new round. Players who chose to spectate (SpectateMode::Requested) keep spectating. This is collected first
		// because SetPlayerSpectateMode() mutates the active player list.
		SmallVector<Actors::Player*, 0> toRevive;
		for (auto& [playerPeer, peerDesc] : _networkManager->GetPeers()) {
			if (peerDesc->Player != nullptr && (peerDesc->IsSpectating & SpectateMode::Mask) == SpectateMode::Forced) {
				toRevive.push_back(peerDesc->Player);
			}
		}
		for (auto* player : toRevive) {
			SetPlayerSpectateMode(player, SpectateMode::None);
		}

		// (Re)build the flags at round start. They are rebuilt here (rather than only at level load) so the spawn is
		// broadcast to all currently-synchronized players - at level-load time no client is connected yet, so the
		// load-time spawn would only reach late joiners via the per-peer sync.
		if (UsesCtfFlags(_networkManager->GetServerConfiguration().GameMode)) {
			BuildCtfBases();
		}

		// The game mode builds its objects again when the round starts
		ClearGameModeObjects();
		for (auto* player : _players) {
			SyncPlayerModeState(player);
		}
	}

	Vector2f MpLevelHandler::GetSpawnPoint(PlayerType playerType, std::uint8_t team)
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.GameMode != MpGameMode::Cooperation) {
			// As measured in JJ2+, any start of Jazz or Spaz too, and the multiplayer ones by team only if every team has one
			SmallVector<Vector2f, 0> candidates;
			_eventMap->CollectSpawnPositions(0x01 | 0x02, candidates);
			bool splitByTeam = IsTeamGameMode(serverConfig.GameMode);
			std::uint8_t teamCount = GetTeamCount();
			for (std::uint8_t i = 0; i < teamCount && splitByTeam; i++) {
				splitByTeam = std::any_of(_multiplayerSpawnPoints.begin(), _multiplayerSpawnPoints.end(), [i](const MultiplayerSpawnPoint& spawnPoint) {
					return (spawnPoint.Team == i);
				});
			}
			for (const auto& spawnPoint : _multiplayerSpawnPoints) {
				if (!splitByTeam || spawnPoint.Team == team) {
					candidates.push_back(spawnPoint.Pos);
				}
			}
			if (!candidates.empty()) {
				return candidates[Random().Next(0, (std::uint32_t)candidates.size())];
			}
		}

		if (!_multiplayerSpawnPoints.empty()) {
			return _multiplayerSpawnPoints[Random().Next(0, _multiplayerSpawnPoints.size())].Pos;
		} else {
			Vector2f spawnPosition = EventMap()->GetSpawnPosition(playerType);
			if (spawnPosition.X >= 0.0f && spawnPosition.Y >= 0.0f) {
				return spawnPosition;
			}
			return EventMap()->GetSpawnPosition(PlayerType::Jazz);
		}
	}

	void MpLevelHandler::ResolveTeamBases(Vector2f (&bases)[MaxTeamCount])
	{
		std::uint8_t teamCount = GetTeamCount();

		// The bases of the level (JJ2 CtfBase events carry the team in param 0)
		bool isKnown[MaxTeamCount] = {};
		_eventMap->ForEachEvent([&](Events::EventMap::EventTile& e, std::int32_t x, std::int32_t y) {
			if (e.Event == EventType::CtfBase) {
				std::uint8_t team = e.EventParams[0];
				if (team < teamCount && !isKnown[team]) {
					isKnown[team] = true;
					bases[team] = Vector2f(x * Tiles::TileSet::DefaultTileSize, y * Tiles::TileSet::DefaultTileSize - 8.0f);
				}
			}
			return true;
		}, true);	// An off-grid base comes with the tile its position is in

		// A team without one gets the start that is the farthest from the bases of the others, one of its own if it has any
		SmallVector<Vector2f, 0> starts;
		_eventMap->CollectSpawnPositions(0x01 | 0x02, starts);
		for (const auto& spawnPoint : _multiplayerSpawnPoints) {
			starts.push_back(spawnPoint.Pos);
		}
		for (std::uint8_t team = 0; team < teamCount; team++) {
			if (isKnown[team]) {
				continue;
			}
			SmallVector<Vector2f, 0> ownStarts;
			for (const auto& spawnPoint : _multiplayerSpawnPoints) {
				if (spawnPoint.Team == team) {
					ownStarts.push_back(spawnPoint.Pos);
				}
			}
			bases[team] = EventMap()->GetSpawnPosition(PlayerType::Jazz);
			float bestDistance = -1.0f;
			for (Vector2f pos : (!ownStarts.empty() ? ownStarts : starts)) {
				float distance = FLT_MAX;
				for (std::uint8_t other = 0; other < teamCount; other++) {
					if (isKnown[other]) {
						distance = std::min(distance, (pos - bases[other]).SqrLength());
					}
				}
				if (bestDistance < distance) {
					bestDistance = distance;
					bases[team] = pos;
				}
			}
			isKnown[team] = true;
		}

		for (std::uint8_t team = 0; team < MaxTeamCount; team++) {
			// The base sprites are anchored one tile above the ground
			bases[team].Y += Tiles::TileSet::DefaultTileSize;
		}
	}

	bool MpLevelHandler::IsTrackNeeded() const
	{
		// The race ranking needs the track even with the minimap disabled, other modes only for the minimap. An online
		// server can't know whether its clients show it, but a local game shows only its own: tracing the track of a level
		// without waypoints takes seconds on the older consoles, where the minimap is hidden by default, so it's left until
		// the minimap is first shown there (see MpHUD::DrawMinimap())
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.GameMode == MpGameMode::Race || serverConfig.GameMode == MpGameMode::TeamRace) {
			return true;
		}
		return (IsMinimapAllowed() && (!_isLocalSession || PreferencesCache::ShowMinimap));
	}

	void MpLevelHandler::BuildTrackCheckpoints()
	{
		// (Re)builds the track geometry from the current level - the minimap in any mode, and in race modes also the
		// race checkpoints of the position ranking. Called on the server at level load and whenever the game mode is
		// switched at runtime, if the mode needs it (see SetGameMode()). Safe to call repeatedly.
		_trackCheckpointsBuilt = true;
		_raceCheckpoints.clear();
		_orderedRaceCheckpoints.clear();
		_raceStartMarkers.clear();
		_raceCheckpointsOrdered = false;
		_minimapBoundsMin = Vector2i(0, 0);
		_minimapBoundsMax = Vector2i(0, 0);

		// Outside race modes a "Set Lap" warp is not the start/finish line of anything, so it's not marked
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		bool isRace = (serverConfig.GameMode == MpGameMode::Race || serverConfig.GameMode == MpGameMode::TeamRace);

		_eventMap->ForEachEvent([this, isRace](Events::EventMap::EventTile& e, std::int32_t x, std::int32_t y) {
			// A coin warp counts a lap the same way, see BonusWarp::Activate()
			if (e.Event == EventType::WarpOrigin || e.Event == EventType::WarpCoinBonus) {
				if (e.EventParams[2] != 0) {
					_raceCheckpoints.emplace_back(Vector2i(x, y));
					if (isRace) {
						_raceStartMarkers.emplace_back(Vector2i(x, y));
					}
				}
			} else if (e.Event == EventType::AreaEndOfLevel) {
				_raceCheckpoints.emplace_back(Vector2i(x, y));
			} else if (e.Event == EventType::RaceCheckpoint) {
				_orderedRaceCheckpoints.push_back({ Vector2i(x, y), (std::uint16_t)e.EventParams[0], e.EventParams[1] });
				_raceCheckpoints.emplace_back(Vector2i(x, y));
			}
			return true;
		}, true);	// An off-grid waypoint comes with the tile its position is in

		ConsolidateRaceCheckpoints();

		// The ordered checkpoints are always built: they drive both the minimap AND the race position ranking
		// (how far each player is along the track). Whether the minimap is actually shown/synced is controlled
		// separately by IsMinimapAllowed() at the display/sync sites.
		if (!_orderedRaceCheckpoints.empty()) {
			// Merge waypoints that share the same (Order, Group) to their unweighted center (JJ2+ rule),
			// then order the polyline by (Group, Order) so the minimap can connect subsequent numbers.
			ConsolidateOrderedRaceCheckpoints();
		} else {
			// Original levels have no waypoints placed; trace the walkable track and place them automatically
			GenerateTrackCheckpointsFromGeometry();
		}
	}

	void MpLevelHandler::ConsolidateRaceCheckpoints()
	{
		static const Vector2i Directions[] = {
			{0, 1}, {1, 0}, {0, -1}, {-1, 0}
		};

		HashMap<Vector2i, std::int32_t, TileCoordHash> tiles;
		HashMap<Vector2i, std::int32_t, TileCoordHash> visited;
		SmallVector<Vector2i, 64> group;
		std::queue<Vector2i> q;

		tiles.reserve(_raceCheckpoints.size());
		for (const auto& tile : _raceCheckpoints) {
			tiles.emplace(tile, 1);
		}

		_raceCheckpoints.clear();

		for (const auto& [tile, priority] : tiles) {
			if (!visited.try_emplace(tile, 1).second) {
				continue;
			}

			q.push(tile);
			group.clear();

			while (!q.empty()) {
				Vector2i current = q.front(); q.pop();
				group.push_back(current);

				for (const auto& dir : Directions) {
					Vector2i neighbor = Vector2i(current.X + dir.X, current.Y + dir.Y);
					if (tiles.contains(neighbor) && !visited.contains(neighbor)) {
						q.push(neighbor);
						visited.emplace(neighbor, 1);
					}
				}
			}

			if (group.size() == 1) {
				_raceCheckpoints.push_back(group[0]);
			} else {
				// Calculate center
				std::int32_t sumX = 0, sumY = 0;
				for (const auto& coord : group) {
					sumX += coord.X;
					sumY += coord.Y;
				}
				_raceCheckpoints.emplace_back(sumX / group.size(), sumY / group.size());
			}
		}
	}

	void MpLevelHandler::ConsolidateOrderedRaceCheckpoints()
	{
		if (_orderedRaceCheckpoints.empty()) {
			return;
		}

		// Order the polyline by (Group, Order) so the minimap can connect subsequent TextID numbers within each group
		nCine::sort(_orderedRaceCheckpoints.begin(), _orderedRaceCheckpoints.end(), [](const RaceCheckpoint& a, const RaceCheckpoint& b) {
			return (a.Group != b.Group ? a.Group < b.Group : a.Order < b.Order);
		});

		// Merge waypoints that share the same (Order, Group) into their unweighted center (JJ2+ rule)
		SmallVector<RaceCheckpoint, 0> merged;
		std::int32_t count = (std::int32_t)_orderedRaceCheckpoints.size();
		for (std::int32_t i = 0; i < count;) {
			std::int32_t j = i;
			std::int64_t sumX = 0, sumY = 0;
			while (j < count && _orderedRaceCheckpoints[j].Order == _orderedRaceCheckpoints[i].Order
							 && _orderedRaceCheckpoints[j].Group == _orderedRaceCheckpoints[i].Group) {
				sumX += _orderedRaceCheckpoints[j].Tile.X;
				sumY += _orderedRaceCheckpoints[j].Tile.Y;
				j++;
			}
			std::int32_t n = j - i;
			merged.push_back({ Vector2i((std::int32_t)(sumX / n), (std::int32_t)(sumY / n)), _orderedRaceCheckpoints[i].Order, _orderedRaceCheckpoints[i].Group });
			i = j;
		}

		_orderedRaceCheckpoints = Death::move(merged);
		_raceCheckpointsOrdered = true;

		// Minimap extent covers all waypoints and start markers
		Vector2i boundsMin(INT32_MAX, INT32_MAX), boundsMax(INT32_MIN, INT32_MIN);
		auto includeBounds = [&boundsMin, &boundsMax](Vector2i t) {
			if (t.X < boundsMin.X) { boundsMin.X = t.X; }
			if (t.Y < boundsMin.Y) { boundsMin.Y = t.Y; }
			if (t.X > boundsMax.X) { boundsMax.X = t.X; }
			if (t.Y > boundsMax.Y) { boundsMax.Y = t.Y; }
		};
		for (const auto& cp : _orderedRaceCheckpoints) {
			includeBounds(cp.Tile);
		}
		for (const auto& m : _raceStartMarkers) {
			includeBounds(m);
		}
		_minimapBoundsMin = boundsMin;
		_minimapBoundsMax = boundsMax;

		LOGI("Minimap track: {} authored waypoints, bounds [{}, {}]-[{}, {}]",
			(std::int32_t)_orderedRaceCheckpoints.size(), boundsMin.X, boundsMin.Y, boundsMax.X, boundsMax.Y);
	}

	void MpLevelHandler::GenerateTrackCheckpointsFromGeometry()
	{
		// A race goes around the track, every other mode shows the way from the start to the level exit
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		bool isRace = (serverConfig.GameMode == MpGameMode::Race || serverConfig.GameMode == MpGameMode::TeamRace);
		GenerateRaceRouteFromGeometry(_tileMap.get(), _eventMap.get(), isRace ? TrackRouteType::Lap : TrackRouteType::LevelExit,
			GetWaterLevel(), _multiplayerSpawnPoints, _raceStartMarkers, _orderedRaceCheckpoints, _minimapBoundsMin, _minimapBoundsMax,
			_raceCheckpointsOrdered);
	}

	void MpLevelHandler::ClearCarried(PeerDescriptor& peerDesc)
	{
		MpGameMode gameMode = GetGameMode();
		if (gameMode == MpGameMode::HeadHunters || gameMode == MpGameMode::FlagRun) {
			peerDesc.ModeCarried = 0;
		}
	}

	void MpLevelHandler::WarpAllPlayersToStart()
	{
		// TODO: Reset ambient lighting
		// Everybody in cooperation could share one before the mode was changed
		LimitCameraView(nullptr, Vector2f::Zero, 0, 0);
		for (auto* player : _players) {
			// Touched during the pregame, the client would hold the player there
			LimitCameraViewOfPlayer(player, 0, 0);

			// A warp shows the player, which a spectator must never be
			if (player->_playerType == PlayerType::Spectate) {
				continue;
			}

			Vector2f spawnPosition = GetSpawnPoint(player->_playerTypeOriginal, static_cast<MpPlayer*>(player)->GetPeerDescriptor()->Team);
			player->SetModifier(Actors::Player::Modifier::None);
			player->SetShield(ShieldType::None, 0.0f);
			player->SetDizzy(0.0f);
			player->WarpToPosition(spawnPosition, WarpFlags::Default);

			if (auto mpPlayer = runtime_cast<PlayerOnServer>(player)) {
				mpPlayer->_canTakeDamage = true;
			}
		}
	}

	void MpLevelHandler::RollbackLevelState(bool isRoundStart)
	{
#if defined(WITH_ANGELSCRIPT)
		std::size_t actorCount = _actors.size();
		SmallVector<Vector2i, 0> keptTiles;
#endif
		_eventMap->RollbackToCheckpoint();
		_tileMap->RollbackToCheckpoint(isRoundStart);

		for (std::size_t i = 0; i < _actors.size(); i++) {
			auto& actor = _actors[i];
			// Despawn all actors that were created after the last checkpoint
			if (actor->_spawnFrames > _checkpointFrames && !actor->GetState(Actors::ActorState::PreserveOnRollback)) {
				bool isFromLevel = ((actor->_state & (Actors::ActorState::IsCreatedFromEventMap | Actors::ActorState::IsFromGenerator)) != Actors::ActorState::None);
#if defined(WITH_ANGELSCRIPT)
				// JJ2+ resets nothing when a round starts, a script wouldn't know that its objects are gone
				if (isRoundStart && i < actorCount && !actor->GetState(Actors::ActorState::IsDestroyed) && _scripts != nullptr && _scripts->IsObjectOfScript(actor.get())) {
					if (isFromLevel) {
						keptTiles.push_back(actor->_originTile);
					}
					continue;
				}
#endif
				if (isFromLevel) {
					Vector2i originTile = actor->_originTile;
					if ((actor->_state & Actors::ActorState::IsFromGenerator) == Actors::ActorState::IsFromGenerator) {
						_eventMap->ResetGenerator(originTile.X, originTile.Y);
					}

					_eventMap->Deactivate(originTile.X, originTile.Y);
				}

				actor->_state |= Actors::ActorState::IsDestroyed;
			}
		}

		if (_activeBoss != nullptr && _activeBoss->GetState(Actors::ActorState::IsDestroyed)) {
			// It's created again with the level events, the area activates a boss only if none is active
			_activeBoss->OnDeactivatedBoss();
			_activeBoss = nullptr;
		}

#if defined(WITH_ANGELSCRIPT)
		if (isRoundStart && _scripts != nullptr) {
			_scripts->OnRoundStarting();
			for (Vector2i originTile : keptTiles) {
				_eventMap->Activate(originTile.X, originTile.Y);
			}
		}
#endif

		// Synchronize tilemap (the rolled-back tilemap is already the one a local session renders)
		if (!_isLocalSession) {
			// TODO: Use deflate compression here?
			// The server trigger of the level stays on for the server
			if (_serverTriggerId >= 0) {
				LevelHandler::SetTrigger((std::uint8_t)_serverTriggerId, true);
			}
			MemoryStream packet(40 * 1024);
			_tileMap->SerializeResumableToStream(packet);
			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::SyncTileMap, packet);
			// The tile map carries the triggers as the server has them
			for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
				if (peerDesc->LevelState >= PeerLevelState::LevelSynchronized) {
					SendSpecialTriggersToPeer(peer);
				}
			}
		}

		if (!isRoundStart) {
			BeginPlayMusic(_musicDefaultPath);
#if defined(WITH_ANGELSCRIPT)
			// As a local game going back to a checkpoint, the clients go back on their own (see OnLocalLevelReload())
			if (_scripts != nullptr) {
				_scripts->OnLevelReload();
			}
#endif
		}
	}

	StringView MpLevelHandler::BuildWebhookStandings(SmallVectorImpl<WebhookClient::LeaderboardEntry>& entries, std::int32_t onlyTeam)
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();

		StringView scoreLabel;
		switch (serverConfig.GameMode) {
			case MpGameMode::Battle:
			case MpGameMode::TeamBattle:
			// Per-player captures aren't tracked in CTF, so its players are ranked by kills
			case MpGameMode::CaptureTheFlag: scoreLabel = "kills"_s; break;
			case MpGameMode::Race:
			case MpGameMode::TeamRace: scoreLabel = "laps"_s; break;
			case MpGameMode::TreasureHunt:
			case MpGameMode::TeamTreasureHunt: scoreLabel = "treasure"_s; break;
			case MpGameMode::LastRabbitStanding:
			case MpGameMode::TeamLastRabbitStanding: scoreLabel = "lives"_s; break;
			case MpGameMode::Jailbreak:
			case MpGameMode::DeathCaptureTheFlag:
			case MpGameMode::Domination: scoreLabel = "kills"_s; break;
			case MpGameMode::RoastTag:
			case MpGameMode::ExtendedLastRabbitStanding:
			case MpGameMode::Pestilence:
			case MpGameMode::FlagRun:
			case MpGameMode::HeadHunters: scoreLabel = "points"_s; break;
			// Cooperation has no ranking, and an unknown mode has no metric to rank by
			default: return {};
		}

		MpGameMode gameMode = serverConfig.GameMode;
		bool isRace = (gameMode == MpGameMode::Race || gameMode == MpGameMode::TeamRace);
		IGameMode* activeMode = (IsCustomGameMode(gameMode) ? _gameMode.get() : nullptr);

		auto getScore = [gameMode, activeMode](const PeerDescriptor& peerDesc) -> std::uint32_t {
			if (activeMode != nullptr) {
				return activeMode->GetStateScore(peerDesc);
			}
			switch (gameMode) {
				case MpGameMode::Race:
				case MpGameMode::TeamRace: return peerDesc.Laps;
				case MpGameMode::TreasureHunt:
				case MpGameMode::TeamTreasureHunt: return peerDesc.TreasureCollected;
				default: return peerDesc.Kills;
			}
		};
		// Races are decided by the accumulated lap time, everything else by fewer deaths
		auto getTiebreaker = [isRace](const PeerDescriptor& peerDesc) -> float {
			return (isRace ? peerDesc.LapsElapsedFrames : (float)peerDesc.Deaths);
		};

		SmallVector<std::shared_ptr<PeerDescriptor>, 32> sorted;
		for (auto* player : _players) {
			auto peerDesc = static_cast<MpPlayer*>(player)->GetPeerDescriptor();
			// Players that completed a race are moved to spectate mode, but they are the ones the standings are
			// mostly made of, so they are never filtered out here
			if ((peerDesc->IsSpectating != SpectateMode::None && peerDesc->RaceFinishOrder == 0 && !IsPlayerEliminated(static_cast<MpPlayer*>(player))) ||
				(onlyTeam >= 0 && peerDesc->Team != (std::uint8_t)onlyTeam)) {
				continue;
			}
			sorted.push_back(Death::move(peerDesc));
		}

		nCine::sort(sorted.begin(), sorted.end(), [&getScore, &getTiebreaker](const auto& a, const auto& b) {
			std::uint32_t scoreA = getScore(*a), scoreB = getScore(*b);
			// Higher score first, then the lower tiebreaker (fewer deaths, or a faster lap time)
			return (scoreA != scoreB ? scoreA > scoreB : getTiebreaker(*a) < getTiebreaker(*b));
		});

		for (auto& peerDesc : sorted) {
			// The names are owned by the descriptors, which outlive the synchronous webhook call
			entries.push_back({ peerDesc->PlayerName, getScore(*peerDesc) });
		}

		return scoreLabel;
	}

	float MpLevelHandler::CalculateRaceProgress(Vector2f pos, float lastProgress, float& trackLength)
	{
		constexpr float TS = (float)Tiles::TileSet::DefaultTileSize;
		// No player can travel further than this along the track between two recalculations, so a segment beyond
		// that window belongs to another part of the track that only happens to run close by
		constexpr float MaxProgressStep = 1600.0f;
		// ... unless the player isn't anywhere near that window anymore (they respawned or warped somewhere else),
		// in which case the globally nearest segment is the better guess
		constexpr float MaxSnapDistSq = 400.0f * 400.0f;

		std::int32_t n = (std::int32_t)_orderedRaceCheckpoints.size();
		float bestDistSq = FLT_MAX, bestProgress = 0.0f;
		float coherentDistSq = FLT_MAX, coherentProgress = 0.0f;
		float cumulative = 0.0f;

		for (std::int32_t k = 0; k + 1 < n; k++) {
			// A group change marks a teleport: advance progress a little but don't project onto the
			// (level-spanning) warp segment, so the gap doesn't distort the ranking
			if (_orderedRaceCheckpoints[k].Group != _orderedRaceCheckpoints[k + 1].Group) {
				cumulative += 1.0f;
				continue;
			}

			Vector2f a(_orderedRaceCheckpoints[k].Tile.X * TS, _orderedRaceCheckpoints[k].Tile.Y * TS);
			Vector2f b(_orderedRaceCheckpoints[k + 1].Tile.X * TS, _orderedRaceCheckpoints[k + 1].Tile.Y * TS);
			float abx = b.X - a.X, aby = b.Y - a.Y;
			float segLenSq = abx * abx + aby * aby;
			float segLen = std::sqrt(segLenSq);
			float t = 0.0f;
			if (segLenSq > 0.0001f) {
				t = ((pos.X - a.X) * abx + (pos.Y - a.Y) * aby) / segLenSq;
				t = (t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t));
			}
			float dx = pos.X - (a.X + abx * t), dy = pos.Y - (a.Y + aby * t);
			float distSq = dx * dx + dy * dy;
			float progress = cumulative + t * segLen;

			if (distSq < bestDistSq) {
				bestDistSq = distSq;
				bestProgress = progress;
			}
			if (distSq < coherentDistSq && progress > lastProgress - MaxProgressStep && progress < lastProgress + MaxProgressStep) {
				coherentDistSq = distSq;
				coherentProgress = progress;
			}

			cumulative += segLen;
		}

		trackLength = cumulative;
		return (coherentDistSq < MaxSnapDistSq ? coherentProgress : bestProgress);
	}

	void MpLevelHandler::CalculatePositionInRound(bool forceSend)
	{
		SmallVector<Pair<MpPlayer*, std::uint32_t>, 128> sortedPlayers;
		SmallVector<Pair<MpPlayer*, std::uint32_t>, 128> sortedDeadPlayers;
		auto& serverConfig = _networkManager->GetServerConfiguration();

		if (serverConfig.GameMode == MpGameMode::Unknown || serverConfig.GameMode == MpGameMode::Cooperation) {
			return;
		}

		for (auto* player : _players) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			// A player that already finished the race is in (forced) spectate mode, but still holds a position -
			// their finishing order, which no one still racing can beat
			bool finishedRace = (peerDesc->RaceFinishOrder != 0);
			// An eliminated player watches the rest of the round, but keeps the position it was eliminated in
			bool isDead = (IsPlayerEliminated(mpPlayer) && !finishedRace);
			if (peerDesc->IsSpectating != SpectateMode::None && !finishedRace && !isDead) {
				// Not ranked anymore, the position would be awarded with points when the round ends
				peerDesc->PositionInRound = 0;
				peerDesc->PointsInRound = 0;
				continue;
			}

			std::uint32_t roundPoints = 0;
			switch (serverConfig.GameMode) {
				case MpGameMode::Battle: {
					roundPoints = peerDesc->Kills;
					break;
				}
				case MpGameMode::TeamBattle:
				case MpGameMode::TeamTreasureHunt:
				case MpGameMode::CaptureTheFlag: {
					// These never had a ranking of their own
					break;
				}
				case MpGameMode::Race:
				case MpGameMode::TeamRace: {
					// 1 hour penalty for every unfinished lap
					//roundPoints = (std::uint32_t)(peerDesc->LapsElapsedFrames + (serverConfig.TotalLaps - peerDesc->Laps) * 3600.0f * FrameTimer::FramesPerSecond);

					if (finishedRace) {
						// Finishers rank by the order they crossed the finish line in, ahead of everyone still racing
						// (which always carries a penalty for at least one unfinished lap; lower is better in races)
						roundPoints = peerDesc->RaceFinishOrder;
						break;
					}

					// Every unfinished lap is a fixed penalty, so the ranking is decided by laps first and by the
					// distance still to go inside the current lap second. The lap count is capped so the penalties of
					// a race with an absurd lap target can't overflow.
					std::uint32_t totalLaps = std::max<std::uint32_t>(serverConfig.TotalLaps, 1);
					std::uint32_t lapsLeft = (peerDesc->Laps < totalLaps ? totalLaps - peerDesc->Laps : 1);
					const std::uint32_t lapPenalty = std::min<std::uint32_t>(lapsLeft, 90) * (UINT32_MAX / 100);

					Vector2f pos = mpPlayer->_pos;
					if (_raceCheckpointsOrdered && _orderedRaceCheckpoints.size() >= 2) {
						// Rank by how far along the track the player is: project the player's position onto the ordered
						// checkpoint polyline and measure the arc length travelled. Players closer to the finish (more
						// distance travelled, then more laps) rank higher.
						float trackLength;
						float progress = CalculateRaceProgress(pos, peerDesc->RaceProgress, trackLength);
						peerDesc->RaceProgress = progress;

						float remaining = trackLength - progress;
						roundPoints = (std::uint32_t)(remaining < 0.0f ? 0.0f : remaining) + lapPenalty;
					} else {
						// No usable track (a level without waypoints where the route couldn't be derived either) -
						// fall back to the distance to the nearest checkpoint as a rough within-lap tiebreaker
						float nearestCheckpoint = FLT_MAX;
						for (auto checkpointPos : _raceCheckpoints) {
							float length = (pos - Vector2f(checkpointPos.X * Tiles::TileSet::DefaultTileSize, checkpointPos.Y * Tiles::TileSet::DefaultTileSize)).Length();
							if (nearestCheckpoint > length) {
								nearestCheckpoint = length;
							}
						}

						roundPoints = (nearestCheckpoint < FLT_MAX ? (std::uint32_t)nearestCheckpoint : 0) + lapPenalty;
					}
					break;
				}
				case MpGameMode::TreasureHunt: {
					roundPoints = peerDesc->TreasureCollected;
					break;
				}
				default: {
					roundPoints = GetPlayerRoundScore(mpPlayer);
					break;
				}
			}

			// Somebody who already crossed the finish line can't be eliminated out of their position
			if (isDead) {
				sortedDeadPlayers.push_back(pair(mpPlayer, roundPoints));
			} else {
				sortedPlayers.push_back(pair(mpPlayer, roundPoints));
			}
		}

		bool lessWins = (serverConfig.GameMode == MpGameMode::Race || serverConfig.GameMode == MpGameMode::TeamRace);
		if (lessWins) {
			const auto comparator = [](const auto& a, const auto& b) -> bool {
				return a.second() < b.second();
			};
			nCine::sort(sortedPlayers.begin(), sortedPlayers.end(), comparator);
			nCine::sort(sortedDeadPlayers.begin(), sortedDeadPlayers.end(), comparator);
		} else {
			const auto comparator = [](const auto& a, const auto& b) -> bool {
				return a.second() > b.second();
			};
			nCine::sort(sortedPlayers.begin(), sortedPlayers.end(), comparator);
			nCine::sort(sortedDeadPlayers.begin(), sortedDeadPlayers.end(), comparator);
		}

		bool positionsChanged = false;

		std::uint32_t currentPos = 1;
		std::uint32_t prevPos = 0;
		for (std::int32_t i = 0; i < sortedPlayers.size(); i++) {
			std::uint32_t pos, points = sortedPlayers[i].second();
			if (sortedPlayers[i].second() == 0) {
				pos = 0;	// Don't assign valid position if player has no points
			} else if (i > 0 && points == sortedPlayers[i - 1].second()) {
				pos = prevPos;
			} else {
				pos = currentPos;
				prevPos = currentPos;
			}
			
			currentPos++;

			auto peerDesc = sortedPlayers[i].first()->GetPeerDescriptor();
			if (peerDesc->PointsInRound != points || peerDesc->PositionInRound != pos) {
				peerDesc->PointsInRound = points;
				peerDesc->PositionInRound = pos;
				positionsChanged = true;
			}
		}

		for (std::int32_t i = 0; i < sortedDeadPlayers.size(); i++) {
			std::uint32_t pos, points = sortedDeadPlayers[i].second();
			if (points == 0) {
				pos = 0;	// Don't assign valid position if player has no points
			} else if (i > 0 && points == sortedDeadPlayers[i - 1].second()) {
				pos = prevPos;
			} else {
				pos = currentPos;
				prevPos = currentPos;
			}

			currentPos++;

			auto peerDesc = sortedDeadPlayers[i].first()->GetPeerDescriptor();
			if (peerDesc->PointsInRound != points || peerDesc->PositionInRound != pos) {
				peerDesc->PointsInRound = points;
				peerDesc->PositionInRound = pos;
				positionsChanged = true;
			}
		}

		// The host reads PositionInRound straight off the descriptors updated above
		if ((positionsChanged || forceSend) && !_isLocalSession) {
			MemoryStream packet(4 + (sortedPlayers.size() + sortedDeadPlayers.size()) * 12);
			packet.WriteVariableUint32(sortedPlayers.size() + sortedDeadPlayers.size());
			for (std::int32_t i = 0; i < sortedPlayers.size(); i++) {
				auto peerDesc = sortedPlayers[i].first()->GetPeerDescriptor();
				packet.WriteVariableUint32(sortedPlayers[i].first()->_playerIndex);
				packet.WriteVariableUint32(peerDesc->PositionInRound);
				packet.WriteVariableUint32(peerDesc->PointsInRound);
			}
			for (std::int32_t i = 0; i < sortedDeadPlayers.size(); i++) {
				auto peerDesc = sortedDeadPlayers[i].first()->GetPeerDescriptor();
				packet.WriteVariableUint32(sortedDeadPlayers[i].first()->_playerIndex);
				packet.WriteVariableUint32(peerDesc->PositionInRound);
				packet.WriteVariableUint32(peerDesc->PointsInRound);
			}
			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState != PeerLevelState::Unknown);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::UpdatePositionsInRound, packet);
		}
	}

	void MpLevelHandler::CheckGameEnds()
	{
		// Win-condition evaluation is server-authoritative (it ends the round and broadcasts the result); clients only
		// receive the outcome, so this must never run on a client even though they now host a game-mode object for the HUD.
		if DEATH_UNLIKELY(!_isServer) {
			return;
		}

		if DEATH_UNLIKELY(_levelState != LevelState::Running) {
			return;
		}

		CalculatePositionInRound();

		auto& serverConfig = _networkManager->GetServerConfiguration();

		// Keep clients' team scores up to date for the HUD
		SyncTeamScores();

		// Modes that own their round logic decide their win condition; the rest fall back to the legacy checks below
		if (_gameMode != nullptr && _gameMode->OwnsRoundLogic()) {
			GameEndResult result = _gameMode->CheckGameEnds(*this);
			if (result.ShouldEnd) {
				if (result.WithTeam) {
					EndGameWithTeam(result.WinnerTeam);
				} else {
					EndGame(static_cast<MpPlayer*>(result.Winner));
				}
				return;
			}
			// The mode doesn't have to know that players who died too often are out, see IsPlayerEliminated()
		}

		if (serverConfig.GameMode != MpGameMode::Cooperation && serverConfig.Elimination) {
			if (IsTeamGameMode(serverConfig.GameMode)) {
				// Team elimination: a team is out when all its non-spectating members are out; last team wins
				std::uint8_t teamCount = GetTeamCount();
				bool teamAlive[MaxTeamCount] = {};
				for (auto* player : _players) {
					auto* mpPlayer = static_cast<MpPlayer*>(player);
					auto peerDesc = mpPlayer->GetPeerDescriptor();
					// A player that completed a race is in spectate mode, but they are not eliminated
					if ((peerDesc->IsSpectating != SpectateMode::None && peerDesc->RaceFinishOrder == 0) ||
						peerDesc->Team >= teamCount) {
						continue;
					}
					if (peerDesc->Deaths < serverConfig.TotalKills) {
						teamAlive[peerDesc->Team] = true;
					}
				}

				std::int32_t aliveTeams = 0;
				std::uint8_t lastAliveTeam = 0;
				for (std::uint8_t team = 0; team < teamCount; team++) {
					if (teamAlive[team]) {
						aliveTeams++;
						lastAliveTeam = team;
					}
				}

				if (aliveTeams <= 1) {
					if (aliveTeams == 1) {
						EndGameWithTeam(lastAliveTeam);
					} else {
						EndGame(static_cast<MpPlayer*>(nullptr));
					}
					return;
				}
			} else {
				// Last player standing wins: a player is eliminated once their death count reaches the limit.
				// End the round when at most one non-spectating player remains, and that survivor is the winner.
				std::int32_t aliveCount = 0;
				MpPlayer* lastAlive = nullptr;

				for (auto* player : _players) {
					auto* mpPlayer = static_cast<MpPlayer*>(player);
					auto peerDesc = mpPlayer->GetPeerDescriptor();

					// A player that completed a race is in spectate mode, but they are not eliminated
					if (peerDesc->IsSpectating != SpectateMode::None && peerDesc->RaceFinishOrder == 0) {
						continue;
					}

					if (peerDesc->Deaths < serverConfig.TotalKills) {
						aliveCount++;
						lastAlive = mpPlayer;
					}
				}

				if (aliveCount <= 1) {
					EndGame(lastAlive);
					return;
				}
			}
		}

		switch (serverConfig.GameMode) {
			case MpGameMode::Battle: {
				if (!serverConfig.Elimination) {
					for (auto* player : _players) {
						auto* mpPlayer = static_cast<MpPlayer*>(player);
						auto peerDesc = mpPlayer->GetPeerDescriptor();

						if (peerDesc->IsSpectating != SpectateMode::None) {
							continue;
						}

						if (peerDesc->Kills >= serverConfig.TotalKills) {
							EndGame(mpPlayer);
							break;
						}
					}
				}
				break;
			}

			case MpGameMode::TeamBattle: {
				if (!serverConfig.Elimination) {
					std::uint8_t teamCount = GetTeamCount();
					for (std::uint8_t team = 0; team < teamCount; team++) {
						if (GetTeamScore(team) >= serverConfig.TotalKills) {
							EndGameWithTeam(team);
							break;
						}
					}
				}
				break;
			}

			case MpGameMode::CaptureTheFlag: {
				// First team to the required number of captures wins (capture target reuses TotalKills)
				std::uint8_t teamCount = GetTeamCount();
				for (std::uint8_t team = 0; team < teamCount; team++) {
					if (GetTeamScore(team) >= serverConfig.TotalKills) {
						EndGameWithTeam(team);
						break;
					}
				}
				break;
			}

			case MpGameMode::TeamRace: {
				std::uint32_t newFinishers = UpdateRaceFinishers();

				// A team wins when all of its members that took part have completed the required laps
				std::uint8_t teamCount = GetTeamCount();
				for (std::uint8_t team = 0; team < teamCount; team++) {
					bool anyMember = false, allFinished = true;
					for (auto* player : _players) {
						auto* mpPlayer = static_cast<MpPlayer*>(player);
						auto peerDesc = mpPlayer->GetPeerDescriptor();
						if (peerDesc->Team != team) {
							continue;
						}
						if (peerDesc->RaceFinishOrder != 0) {
							// Finishers are in (forced) spectate mode, so they are checked before the spectator skip
							anyMember = true;
							continue;
						}
						if (peerDesc->IsSpectating != SpectateMode::None) {
							continue;
						}
						anyMember = true;
						allFinished = false;
						break;
					}
					if (anyMember && allFinished) {
						EndGameWithTeam(team);
						return;
					}
				}

				if (serverConfig.GetOvertimeSecs() == 0) {
					// Overtime disabled - the race is over the moment somebody crosses the finish line
					if (newFinishers > 0) {
						EndGameWithTeam(FindBestRaceTeam());
					}
					break;
				}

				// The other teams keep racing until the overtime started by the first finisher runs out
				if (_overtimeStarted && (!IsAnyoneStillRacing() || _overtimeTimeLeft <= 0.0f)) {
					EndGameWithTeam(FindBestRaceTeam());
				}
				break;
			}

			case MpGameMode::Race: {
				std::uint32_t newFinishers = UpdateRaceFinishers();

				if (serverConfig.GetOvertimeSecs() == 0) {
					// Overtime disabled - the race is over the moment somebody crosses the finish line
					if (newFinishers > 0) {
						EndGame(FindRaceWinner());
					}
					break;
				}

				// Everyone else keeps racing until they finish too or the overtime runs out
				if (_overtimeStarted && (!IsAnyoneStillRacing() || _overtimeTimeLeft <= 0.0f)) {
					EndGame(FindRaceWinner());
				}
				break;
			}
			
			// Player has to stand on EndOfLevel event with required treasure amount
			/*case MpGameMode::TreasureHunt:
			case MpGameMode::TeamTreasureHunt: {
				for (auto* player : _players) {
					auto* mpPlayer = static_cast<MpPlayer*>(player);
					auto peerDesc = mpPlayer->GetPeerDescriptor();

					if (peerDesc->TreasureCollected >= serverConfig.TotalTreasureCollected) {
						EndGame(mpPlayer);
						break;
					}
				}
				break;
			}*/
		}
	}

	std::uint32_t MpLevelHandler::UpdateRaceFinishers()
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();

		// Collect the players that just completed their last lap before touching any of them - marking a finisher
		// replaces their actor (spectate mode), which mutates _players
		SmallVector<MpPlayer*, 4> finishers;
		for (auto* player : _players) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->IsSpectating != SpectateMode::None || peerDesc->RaceFinishOrder != 0) {
				continue;
			}

			if (peerDesc->Laps >= serverConfig.TotalLaps) {
				finishers.push_back(mpPlayer);
			}
		}

		// Several players can cross the finish line in the same step, so the order they are marked in is the order
		// they completed their last lap in
		nCine::sort(finishers.begin(), finishers.end(), [](MpPlayer* a, MpPlayer* b) {
			return (a->GetPeerDescriptor()->LapsElapsedFrames < b->GetPeerDescriptor()->LapsElapsedFrames);
		});

		for (auto* finisher : finishers) {
			MarkRaceFinisher(finisher);
		}

		return (std::uint32_t)finishers.size();
	}

	void MpLevelHandler::MarkRaceFinisher(MpPlayer* player)
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();
		auto peerDesc = player->GetPeerDescriptor();

		_raceFinishedCount++;
		peerDesc->RaceFinishOrder = _raceFinishedCount;
		// The lap counter stamps the frame the last lap was completed, which is exactly the finishing time
		peerDesc->RaceFinishFrames = peerDesc->LapsElapsedFrames;

		LOGI("Player {} \"{}\" finished the race ({}.)", player->_playerIndex, peerDesc->PlayerName, peerDesc->RaceFinishOrder);

		std::uint32_t overtimeSecs = serverConfig.GetOvertimeSecs();
		if (!_overtimeStarted && overtimeSecs > 0) {
			// The first finisher doesn't end the round - everyone else gets this much time to complete their own laps
			_overtimeTimeLeft = overtimeSecs * FrameTimer::FramesPerSecond;
			_overtimeStarted = true;

			LOGI("Overtime started - {} seconds", overtimeSecs);
			ShowAlertToAllPlayers(ServerMessage(ServerMessageType::RaceFinishedFirst, peerDesc->PlayerName, overtimeSecs));

			// Clients count the remaining time down on their own from here, so the players still racing can see it
			if (!_isLocalSession) {
				MemoryStream packet;
				InitializeOvertimePacket(packet);
				_networkManager->SendTo([this](const Peer& peer) {
					auto targetDesc = _networkManager->GetPeerDescriptor(peer);
					return (targetDesc && targetDesc->LevelState >= PeerLevelState::LevelLoaded);
				}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
			}
		} else {
			ShowAlertToAllPlayers(ServerMessage(ServerMessageType::RaceFinished, peerDesc->PlayerName, peerDesc->RaceFinishOrder));
		}

		// The finisher watches the rest of the race. Switching to spectate mode replaces their actor, and the finish
		// is usually detected in the middle of the warp that completed the last lap, so it's deferred to the end of
		// the frame. The player is looked up again there, because they might disconnect in the meantime.
		auto playerIndex = player->_playerIndex;
		InvokeAsync([this, playerIndex]() {
			for (auto* candidate : _players) {
				auto* mpPlayer = static_cast<MpPlayer*>(candidate);
				if (mpPlayer->_playerIndex == playerIndex && mpPlayer->GetPeerDescriptor()->IsSpectating == SpectateMode::None) {
					SetPlayerSpectateMode(mpPlayer, SpectateMode::Forced);
					break;
				}
			}
		});
	}

	bool MpLevelHandler::IsAnyoneStillRacing()
	{
		for (auto* player : _players) {
			auto peerDesc = static_cast<MpPlayer*>(player)->GetPeerDescriptor();
			// Players that just finished are only moved to spectate mode at the end of the frame, so the finishing
			// order (and not the spectate mode alone) decides whether they are still racing
			if (peerDesc->RaceFinishOrder == 0 && peerDesc->IsSpectating == SpectateMode::None) {
				return true;
			}
		}
		return false;
	}

	MpPlayer* MpLevelHandler::FindRaceWinner()
	{
		// The first player to cross the finish line wins; if the round ended before anybody finished (overtime after
		// a disconnect, or the game time limit), the leader of the standings takes it
		MpPlayer* winner = nullptr;
		std::uint32_t bestOrder = UINT32_MAX, bestPosition = UINT32_MAX;

		for (auto* player : _players) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->RaceFinishOrder != 0) {
				if (peerDesc->RaceFinishOrder < bestOrder) {
					bestOrder = peerDesc->RaceFinishOrder;
					winner = mpPlayer;
				}
			} else if (bestOrder == UINT32_MAX && peerDesc->IsSpectating == SpectateMode::None &&
					peerDesc->PositionInRound > 0 && peerDesc->PositionInRound < bestPosition) {
				bestPosition = peerDesc->PositionInRound;
				winner = mpPlayer;
			}
		}

		return winner;
	}

	std::uint8_t MpLevelHandler::FindBestRaceTeam()
	{
		std::uint8_t teamCount = GetTeamCount();
		std::uint32_t finishedPerTeam[MaxTeamCount] = {};
		std::uint32_t bestOrderPerTeam[MaxTeamCount];
		for (std::uint8_t team = 0; team < MaxTeamCount; team++) {
			bestOrderPerTeam[team] = UINT32_MAX;
		}

		for (auto* player : _players) {
			auto peerDesc = static_cast<MpPlayer*>(player)->GetPeerDescriptor();
			if (peerDesc->RaceFinishOrder == 0 || peerDesc->Team >= teamCount) {
				continue;
			}

			finishedPerTeam[peerDesc->Team]++;
			if (peerDesc->RaceFinishOrder < bestOrderPerTeam[peerDesc->Team]) {
				bestOrderPerTeam[peerDesc->Team] = peerDesc->RaceFinishOrder;
			}
		}

		std::uint8_t bestTeam = 0;
		std::uint32_t bestCount = 0;
		for (std::uint8_t team = 0; team < teamCount; team++) {
			// Most players across the finish line wins; if two teams tie, the one that got there first
			if (finishedPerTeam[team] > bestCount ||
				(finishedPerTeam[team] == bestCount && bestOrderPerTeam[team] < bestOrderPerTeam[bestTeam])) {
				bestCount = finishedPerTeam[team];
				bestTeam = team;
			}
		}

		if (bestCount == 0) {
			// Nobody finished - fall back to the aggregate lap count of each team
			std::uint32_t bestScore = 0;
			for (std::uint8_t team = 0; team < teamCount; team++) {
				std::uint32_t score = GetTeamScore(team);
				if (score > bestScore) {
					bestScore = score;
					bestTeam = team;
				}
			}
		}

		return bestTeam;
	}

	void MpLevelHandler::BuildRoundResults()
	{
		_roundResults.clear();

		MpGameMode gameMode = _networkManager->GetServerConfiguration().GameMode;
		if (gameMode == MpGameMode::Unknown || gameMode == MpGameMode::Cooperation) {
			// Cooperation isn't a competition, so it has nothing to rank
			return;
		}

		bool isRace = (gameMode == MpGameMode::Race || gameMode == MpGameMode::TeamRace);
		// Everybody but the winner is out in the end, so only the order in which they were counts
		bool isLastStanding = (gameMode == MpGameMode::LastRabbitStanding || gameMode == MpGameMode::ExtendedLastRabbitStanding);

		// Refresh the standings one last time; in races this also updates the within-lap progress of everyone still
		// racing, so the players that didn't finish are ranked by how far they actually got
		CalculatePositionInRound();

		SmallVector<MpPlayer*, 0> ranked;
		for (auto* player : _players) {
			ranked.push_back(static_cast<MpPlayer*>(player));
		}

		// Per-player captures aren't tracked in Capture The Flag, so its players are ranked by kills like in Battle
		IGameMode* activeMode = (IsCustomGameMode(gameMode) ? _gameMode.get() : nullptr);
		auto getScore = [gameMode, activeMode](const PeerDescriptor& peerDesc) -> std::uint32_t {
			if (activeMode != nullptr) {
				return activeMode->GetStateScore(peerDesc);
			}
			switch (gameMode) {
				case MpGameMode::Race:
				case MpGameMode::TeamRace: return peerDesc.Laps;
				case MpGameMode::TreasureHunt:
				case MpGameMode::TeamTreasureHunt: return peerDesc.TreasureCollected;
				default: return peerDesc.Kills;
			}
		};

		nCine::sort(ranked.begin(), ranked.end(), [isRace, isLastStanding, &getScore](MpPlayer* a, MpPlayer* b) {
			auto peerDescA = a->GetPeerDescriptor(), peerDescB = b->GetPeerDescriptor();
			if (isRace) {
				bool finishedA = (peerDescA->RaceFinishOrder != 0), finishedB = (peerDescB->RaceFinishOrder != 0);
				if (finishedA != finishedB) {
					// Everyone who completed the race comes before everyone who didn't
					return finishedA;
				}
				if (finishedA) {
					return (peerDescA->RaceFinishOrder < peerDescB->RaceFinishOrder);
				}
				// Neither finished - more completed laps first, then further along the current lap
				if (peerDescA->Laps != peerDescB->Laps) {
					return (peerDescA->Laps > peerDescB->Laps);
				}
				return (peerDescA->RaceProgress > peerDescB->RaceProgress);
			}
			// Higher score first, fewer deaths as the tiebreaker
			std::uint32_t scoreA = getScore(*peerDescA), scoreB = getScore(*peerDescB);
			if (scoreA != scoreB) {
				return (scoreA > scoreB);
			}
			if (!isLastStanding && peerDescA->Deaths != peerDescB->Deaths) {
				return (peerDescA->Deaths < peerDescB->Deaths);
			}
			// Whoever was eliminated later ranks higher (FLT_MAX while still in the round)
			return (peerDescA->DeathElapsedFrames > peerDescB->DeathElapsedFrames);
		});

		std::uint32_t position = 0;
		for (auto* mpPlayer : ranked) {
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			// Players who spectated the round instead of playing it are not ranked at all, eliminated players are
			if (peerDesc->IsSpectating != SpectateMode::None && peerDesc->RaceFinishOrder == 0 && !IsPlayerEliminated(mpPlayer)) {
				if (isRace || isLastStanding) {
					peerDesc->PositionInRound = 0;
				}
				continue;
			}

			position++;
			if (isRace || isLastStanding) {
				// These positions are only known now that the finishing order is complete (the finishers, and who
				// is out, are in spectate mode, so the periodic standings can't rank them), and they decide the
				// championship points awarded by the caller. Every other mode is already ranked by CalculatePositionInRound().
				peerDesc->PositionInRound = position;
			}

			if (position <= MaxRoundResults) {
				RoundResult result;
				result.Name = peerDesc->PlayerName;
				result.ActorID = mpPlayer->_playerIndex;
				result.Position = position;
				result.Score = getScore(*peerDesc);
				result.Extra = (isRace ? 0 : peerDesc->Deaths);
				result.Finished = (peerDesc->RaceFinishOrder != 0);
				result.TimeSecs = (result.Finished
					? std::max(0.0f, (peerDesc->RaceFinishFrames - _roundStartedFrames) * FrameTimer::SecondsPerFrame)
					: 0.0f);
				result.IsLocal = !peerDesc->RemotePeer;
				result.Team = peerDesc->Team;
				_roundResults.push_back(Death::move(result));
			}
		}
	}

	void MpLevelHandler::SyncRoundResultsToAllPlayers()
	{
		if (_isLocalSession || _roundResults.empty()) {
			// Every player of a local session already reads the standings directly
			return;
		}

		MemoryStream packet(8 + _roundResults.size() * 48);
		packet.WriteVariableUint32((std::uint32_t)_roundResults.size());
		for (const auto& result : _roundResults) {
			packet.WriteVariableUint32(result.ActorID);
			packet.WriteVariableUint32(result.Position);
			packet.WriteVariableUint32(result.Score);
			packet.WriteVariableUint32(result.Extra);
			packet.WriteVariableUint32((std::uint32_t)(result.TimeSecs * 1000.0f));
			packet.WriteValue<std::uint8_t>(result.Finished ? 1 : 0);
			packet.WriteValue<std::uint8_t>(result.Team);
			packet.WriteVariableUint32((std::uint32_t)result.Name.size());
			packet.Write(result.Name.data(), (std::uint32_t)result.Name.size());
		}

		_networkManager->SendTo([this](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelLoaded);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::SyncRoundResults, packet);
	}

	void MpLevelHandler::EndGame(MpPlayer* winner)
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();

		// Every competitive round ends with the final standings on screen, which stay up longer than a plain
		// "Winner is ..." alert. This also assigns the final position of every player, which decides the
		// championship points awarded below.
		SyncTeamScores();
		BuildRoundResults();

		float endingDuration = (_roundResults.empty() ? EndingDuration : EndingDurationWithResults);

		_levelState = LevelState::Ending;
		_gameTimeLeft = endingDuration;
		_overtimeStarted = false;

		SetControllableToAllPlayers(false);
		SendLevelStateToAllPlayers();
		SyncRoundResultsToAllPlayers();

		// Fade out
		{
			float fadeOutDelay = endingDuration - 2 * FrameTimer::FramesPerSecond;

			_hud->BeginFadeOut(fadeOutDelay);

			if (!_isLocalSession) {
				MemoryStream packet(4);
				packet.WriteVariableInt32((std::int32_t)fadeOutDelay);

				_networkManager->SendTo([this](const Peer& peer) {
					auto peerDesc = _networkManager->GetPeerDescriptor(peer);
					return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelLoaded);
				}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::FadeOut, packet);
			}
		}

		if (winner != nullptr) {
			auto peerDesc = winner->GetPeerDescriptor();
			ShowAlertToAllPlayers(ServerMessage(ServerMessageType::WinnerIs, peerDesc->PlayerName));
			LOGW("Winner is player {} \"{}\" [{}]", winner->_playerIndex, peerDesc->PlayerName, peerDesc->RemotePeer);
		}

		if (auto webhook = _networkManager->GetWebhook()) {
			SmallVector<WebhookClient::LeaderboardEntry, 16> standings;
			StringView scoreLabel = BuildWebhookStandings(standings);
			webhook->OnRoundEnded(winner != nullptr ? StringView(winner->GetPeerDescriptor()->PlayerName) : StringView(),
				GetLevelDisplayName(), serverConfig.GameMode, { standings.data(), standings.size() }, scoreLabel);
		}

		for (auto* player : _players) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();

			if (peerDesc->PositionInRound > 0 && peerDesc->PositionInRound - 1 < arraySize(PointsPerPosition)) {
				peerDesc->Points += PointsPerPosition[peerDesc->PositionInRound - 1];

				if (peerDesc->RemotePeer) {
					MemoryStream packet(13);
					packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Points);
					packet.WriteVariableUint32(mpPlayer->_playerIndex);
					packet.WriteVariableUint32(peerDesc->Points);
					packet.WriteVariableUint32(serverConfig.TotalPlayerPoints);
					_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
				}
			}
		}
	}

	void MpLevelHandler::EndGameWithTeam(std::uint8_t team)
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();

		// Team modes end with the same final standings board as free-for-all ones (see EndGame), the team scores on top
		SyncTeamScores();
		BuildRoundResults();

		float endingDuration = (_roundResults.empty() ? EndingDuration : EndingDurationWithResults);

		_levelState = LevelState::Ending;
		_gameTimeLeft = endingDuration;
		_overtimeStarted = false;

		SetControllableToAllPlayers(false);
		SendLevelStateToAllPlayers();
		SyncRoundResultsToAllPlayers();

		// Fade out
		{
			float fadeOutDelay = endingDuration - 2 * FrameTimer::FramesPerSecond;

			_hud->BeginFadeOut(fadeOutDelay);

			if (!_isLocalSession) {
				MemoryStream packet(4);
				packet.WriteVariableInt32((std::int32_t)fadeOutDelay);

				_networkManager->SendTo([this](const Peer& peer) {
					auto peerDesc = _networkManager->GetPeerDescriptor(peer);
					return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelLoaded);
				}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::FadeOut, packet);
			}
		}

		ShowAlertToAllPlayers(ServerMessage(ServerMessageType::TeamWins, ServerMessageTeam{team}));
		LOGW("Team {} wins", team);

		if (auto webhook = _networkManager->GetWebhook()) {
			// Only the winning team is listed, ranked by each member's contribution
			SmallVector<WebhookClient::LeaderboardEntry, 16> teamMembers;
			StringView scoreLabel = BuildWebhookStandings(teamMembers, team);
			webhook->OnRoundEndedWithTeamWinner(GetTeamName(team), GetLevelDisplayName(), serverConfig.GameMode,
				{ teamMembers.data(), teamMembers.size() }, scoreLabel);
		}

		// Award championship points to the members of the winning team (a team race puts its finishers into spectate
		// mode, so they are awarded as well - they are the reason the team won)
		for (auto* player : _players) {
			auto* mpPlayer = static_cast<MpPlayer*>(player);
			auto peerDesc = mpPlayer->GetPeerDescriptor();
			if (peerDesc->Team != team ||
				(peerDesc->IsSpectating != SpectateMode::None && peerDesc->RaceFinishOrder == 0 && !IsPlayerEliminated(mpPlayer))) {
				continue;
			}

			peerDesc->Points += PointsPerPosition[0];

			if (peerDesc->RemotePeer) {
				MemoryStream packet(13);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Points);
				packet.WriteVariableUint32(mpPlayer->_playerIndex);
				packet.WriteVariableUint32(peerDesc->Points);
				packet.WriteVariableUint32(serverConfig.TotalPlayerPoints);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::ResolveSpecialTriggers()
	{
		if (_specialTriggersResolved) {
			return;
		}
		_specialTriggersResolved = true;

		// Trigger zones in the bottom row of the level, "position N" is the N-th tile of the row:
		// 1 = team trigger (off = on for red, on = on for blue), 2 = server trigger (on for the server, off for clients),
		// 3 = overtime trigger (see StartModeOvertime()), any other is off for clients
		std::int32_t bottomRow = _eventMap->GetSize().Y - 1;
		_eventMap->ForEachEvent([&](Events::EventMap::EventTile& e, std::int32_t x, std::int32_t y) {
			if (e.Event != EventType::TriggerZone || y != bottomRow) {
				return true;
			}
			std::uint8_t triggerId = e.EventParams[0];
			if (x == 0) {
				_teamTriggerId = triggerId;
				_teamTriggerOnForBlue = (e.EventParams[1] != 0);
			} else if (x == 1) {
				_serverTriggerId = triggerId;
			} else if (x != 2) {
				_clientOffTriggers.push_back(triggerId);
			}
			return true;
		}, false);

		if (_serverTriggerId >= 0) {
			LevelHandler::SetTrigger((std::uint8_t)_serverTriggerId, true);
		}
	}

	bool MpLevelHandler::GetTriggerStateForPeer(const PeerDescriptor& peerDesc, std::uint8_t triggerId, bool state)
	{
		ResolveSpecialTriggers();
		if (triggerId == _teamTriggerId) {
			return ((peerDesc.Team == 0) == _teamTriggerOnForBlue);
		}
		if (triggerId == _serverTriggerId) {
			return false;
		}
		for (std::uint8_t id : _clientOffTriggers) {
			if (id == triggerId) {
				return false;
			}
		}
		return state;
	}

	void MpLevelHandler::SendSpecialTriggersToPeer(const Peer& peer)
	{
		ResolveSpecialTriggers();
		auto peerDesc = _networkManager->GetPeerDescriptor(peer);
		if (peerDesc == nullptr || _isLocalSession) {
			return;
		}

		if (_teamTriggerId >= 0) {
			SendTriggerToPeer(peer, *peerDesc, (std::uint8_t)_teamTriggerId, false);
		}
		if (_serverTriggerId >= 0) {
			SendTriggerToPeer(peer, *peerDesc, (std::uint8_t)_serverTriggerId, false);
		}
		for (std::uint8_t id : _clientOffTriggers) {
			SendTriggerToPeer(peer, *peerDesc, id, false);
		}
	}

	void MpLevelHandler::StartModeOvertime()
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();

		_modeOvertime = true;
		_overtimeScoreCap = 0;
		_gameTimeLeft = serverConfig.GetOvertimeSecs() * FrameTimer::FramesPerSecond;
		_overtimeTimeLeft = _gameTimeLeft;
		_overtimeStarted = true;

		LOGI("Overtime started - {} seconds", serverConfig.GetOvertimeSecs());
		ShowAlertToAllPlayers(ServerMessage(ServerMessageType::Overtime));

		// The overtime trigger - the trigger of a trigger zone at position 3 of the bottom row is set on
		std::int32_t bottomRow = _eventMap->GetSize().Y - 1;
		_eventMap->ForEachEvent([&](Events::EventMap::EventTile& e, std::int32_t x, std::int32_t y) {
			if (e.Event == EventType::TriggerZone && x == 2 && y == bottomRow) {
				SetTrigger(e.EventParams[0], true);
				return false;
			}
			return true;
		}, false);

		_gameMode->OnOvertimeStarted(*this);

		// The state first, the clients end the overtime of the previous round by it
		SendLevelStateToAllPlayers();
		if (!_isLocalSession) {
			MemoryStream packet;
			InitializeOvertimePacket(packet);
			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelLoaded);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::LevelSetProperty, packet);
		}
	}

	void MpLevelHandler::EndGameOnTimeOut()
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();

		if (_gameMode != nullptr) {
			CalculatePositionInRound();
			GameEndResult result = _gameMode->OnTimeOut(*this);
			if (result.StartOvertime && CanStartOvertime()) {
				StartModeOvertime();
				return;
			}
			if (result.ShouldEnd) {
				if (result.WithTeam) {
					EndGameWithTeam(result.WinnerTeam);
				} else {
					if (result.Winner == nullptr) {
						ShowAlertToAllPlayers(ServerMessage(ServerMessageType::RoundEndedInDraw));
					}
					EndGame(static_cast<MpPlayer*>(result.Winner));
				}
				return;
			}
		}

		if (IsTeamGameMode(serverConfig.GameMode)) {
			// Winner is the team with the highest aggregate score; a tie ends in a draw
			std::uint8_t teamCount = GetTeamCount();
			std::uint8_t bestTeam = 0;
			std::uint32_t bestScore = 0;
			bool tied = false;
			for (std::uint8_t team = 0; team < teamCount; team++) {
				std::uint32_t score = GetTeamScore(team);
				if (score > bestScore) {
					bestScore = score;
					bestTeam = team;
					tied = false;
				} else if (score == bestScore) {
					tied = true;
				}
			}

			if (tied || bestScore == 0) {
				ShowAlertToAllPlayers(ServerMessage(ServerMessageType::RoundEndedInDraw));
				EndGame(static_cast<MpPlayer*>(nullptr));
			} else {
				EndGameWithTeam(bestTeam);
			}
			return;
		}

		MpPlayer* winner = nullptr;
		switch (serverConfig.GameMode) {
			case MpGameMode::Battle: {
				std::uint32_t mostKills = 0;
				bool isTied = false;
				for (auto* player : _players) {
					auto* mpPlayer = static_cast<MpPlayer*>(player);
					auto peerDesc = mpPlayer->GetPeerDescriptor();

					if (peerDesc->IsSpectating != SpectateMode::None) {
						continue;
					}

					if (mostKills < peerDesc->Kills) {
						mostKills = peerDesc->Kills;
						winner = mpPlayer;
						isTied = false;
					} else if (mostKills == peerDesc->Kills) {
						isTied = true;
					}
				}
				if (isTied) {
					winner = nullptr;
				}
				break;
			}

			case MpGameMode::Race: {
				// Somebody may well have completed the race before the time ran out, and the standings already know
				// who is ahead of whom (by laps and by the distance covered in the current lap)
				winner = FindRaceWinner();
				break;
			}

			case MpGameMode::TreasureHunt: {
				std::uint32_t mostTreasureCollected = 0;
				bool isTied = false;
				for (auto* player : _players) {
					auto* mpPlayer = static_cast<MpPlayer*>(player);
					auto peerDesc = mpPlayer->GetPeerDescriptor();

					if (peerDesc->IsSpectating != SpectateMode::None) {
						continue;
					}

					if (mostTreasureCollected < peerDesc->TreasureCollected) {
						mostTreasureCollected = peerDesc->TreasureCollected;
						winner = mpPlayer;
						isTied = false;
					} else if (mostTreasureCollected == peerDesc->TreasureCollected) {
						isTied = true;
					}
				}
				if (isTied) {
					winner = nullptr;
				}
				break;
			}

			default: break;
		}

		if (winner == nullptr) {
			ShowAlertToAllPlayers(ServerMessage(ServerMessageType::RoundEndedInDraw));
		}
		EndGame(winner);
	}

	bool MpLevelHandler::ApplyFromPlaylist()
	{
		if (!_isServer) {
			return false;
		}

		auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.PlaylistIndex >= serverConfig.Playlist.size()) {
			return false;
		}

		auto& playlistEntry = serverConfig.Playlist[serverConfig.PlaylistIndex];
		String levelName = ContentResolver::Get().ResolveLevelName(playlistEntry.LevelName);
		bool isSameLevel = (_levelName == levelName && playlistEntry.ReforgedGameplay == _isReforged);
		if (!isSameLevel && !ContentResolver::Get().LevelExists(levelName)) {
			LOGW("Level \"{}\" from the playlist doesn't exist", levelName);
			return false;
		}

		// Scripts are loaded only with a level
		SmallVector<String, 0> mutators, entryMutators;
		MutatorCatalog::Combine({}, serverConfig.Mutators, mutators);
		MutatorCatalog::Combine({}, playlistEntry.Mutators, entryMutators);
		bool hasSameMutators = MutatorCatalog::AreSame(mutators, entryMutators);

		// Override properties
		NetworkManager::ApplyPlaylistEntry(serverConfig, playlistEntry);
		_networkManager->DiscardNextRoundOptions();

		_autoWeightTreasure = (serverConfig.TotalTreasureCollected == 0);

		if (isSameLevel && hasSameMutators && playlistEntry.GameMode != MpGameMode::Cooperation && _nextLevelType == ExitType::None && _levelState != LevelState::Ending) {
			// Level is the same, just change game mode
			SetGameMode(playlistEntry.GameMode);
		} else {
			// Level is different, new level handler needs to be created
			LevelInitialization levelInit;
			PrepareNextLevelInitialization(levelInit);
			levelInit.LevelName = Death::move(levelName);
			levelInit.IsReforged = serverConfig.ReforgedGameplay;
			levelInit.LastExitType = ExitType::Normal;
			HandleLevelChange(Death::move(levelInit));
		}

		return true;
	}

	void MpLevelHandler::RestartPlaylist()
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();

		if (!serverConfig.Playlist.empty()) {
			// The one after the last one is the first one again
			serverConfig.PlaylistIndex = std::int32_t(serverConfig.Playlist.size()) - 1;
			if (SelectNextInPlaylist()) {
				ApplyFromPlaylist();
			} else {
				RestartRound({});
			}
		}
	}

	bool MpLevelHandler::IsPlaylistUsed() const
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		return (serverConfig.PlaylistIndex >= 0 && !serverConfig.Playlist.empty());
	}

	bool MpLevelHandler::IsOnlyRoundInPlaylist() const
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.Playlist.size() != 1) {
			return false;
		}
		// Cooperation goes on through the episode
		const PlaylistEntry& entry = serverConfig.Playlist[0];
		String levelName = ContentResolver::Get().ResolveLevelName(entry.LevelName);
		return (StringUtils::equalsIgnoreCase(levelName, _levelName) || (entry.GameMode == MpGameMode::Cooperation && serverConfig.GameMode == MpGameMode::Cooperation &&
			StringUtils::equalsIgnoreCase(StringView(levelName).partition('/')[0], StringView(_levelName).partition('/')[0])));
	}

	String MpLevelHandler::GetLevelAfterEpisode(StringView nextLevel) const
	{
		auto& resolver = ContentResolver::Get();
		std::optional<Episode> episode = resolver.GetEpisode(StringView(_levelName).partition('/')[0]);
		if (nextLevel == ":end"_s && episode && resolver.GetEpisode(episode->NextEpisode)) {
			// The next episode follows, see GameEventHandler::ChangeLevel()
			return nextLevel;
		}
		// A server can't show the end of the game, it starts over
		if (!nextLevel.empty() && episode && !episode->FirstLevel.empty()) {
			return StringView(_levelName).partition('/')[0] + '/' + episode->FirstLevel;
		}
		return _levelName;
	}

	bool MpLevelHandler::SelectNextInPlaylist()
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();

		std::int32_t count = std::int32_t(serverConfig.Playlist.size());
		for (std::int32_t i = 0; i < count; i++) {
			serverConfig.PlaylistIndex++;
			if (serverConfig.PlaylistIndex >= count) {
				serverConfig.PlaylistIndex = 0;
				if (serverConfig.RandomizePlaylist) {
					Random().Shuffle<PlaylistEntry>(serverConfig.Playlist);
				}
			}
			const String& levelName = serverConfig.Playlist[serverConfig.PlaylistIndex].LevelName;
			if (ContentResolver::Get().LevelExists(ContentResolver::Get().ResolveLevelName(levelName))) {
				return true;
			}
			LOGW("Level \"{}\" from the playlist doesn't exist, skipping it", levelName);
		}
		return false;
	}

	bool MpLevelHandler::SkipInPlaylist()
	{
		if (IsOnlyRoundInPlaylist()) {
			// The rules an admin changed stay
			_networkManager->GetServerConfiguration().PlaylistIndex = 0;
			return RestartRound({});
		}
		return (SelectNextInPlaylist() && ApplyFromPlaylist());
	}

	void MpLevelHandler::ResetPeerPoints()
	{
		_networkManager->ClearDisconnectedPeerPoints();
		for (auto& [playerPeer, peerDesc] : _networkManager->GetPeers()) {
			peerDesc->Points = 0;

			// A peer without its player yet (in the lobby, still loading) learns the points when it spawns
			if (peerDesc->RemotePeer && peerDesc->Player != nullptr) {
				auto& serverConfig = _networkManager->GetServerConfiguration();

				MemoryStream packet(13);
				packet.WriteValue<std::uint8_t>((std::uint8_t)PlayerPropertyType::Points);
				packet.WriteVariableUint32(peerDesc->Player->_playerIndex);
				packet.WriteVariableUint32(peerDesc->Points);
				packet.WriteVariableUint32(serverConfig.TotalPlayerPoints);
				_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
			}
		}
	}

	void MpLevelHandler::SetWelcomeMessage(StringView message)
	{
		if (!_isServer) {
			return;
		}

		_networkManager->SetWelcomeMessage(message);

		if (_isLocalSession) {
			// A local session has no in-game lobby to refresh on other peers
			return;
		}

		std::uint8_t flags = 0x04; // SetLobbyMessage
		StringView welcomeMessage = GetWelcomeMessageForClients();

		MemoryStream packet(6 + welcomeMessage.size());
		packet.WriteValue<std::uint8_t>(flags);
		packet.WriteValue<std::uint8_t>(0x00);
		packet.WriteVariableUint32((std::uint32_t)welcomeMessage.size());
		packet.Write(welcomeMessage.data(), welcomeMessage.size());

		_networkManager->SendTo([this](const Peer& peer) {
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
		}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::ShowInGameLobby, packet);
	}

	StringView MpLevelHandler::GetWelcomeMessageForClients() const
	{
		StringView welcomeMessage = _networkManager->GetServerConfiguration().WelcomeMessage;
		if (welcomeMessage.size() > MaxWelcomeMessageLength) {
			// The clients refuse a longer one
			auto [_, prevChar] = Utf8::PrevChar(welcomeMessage, MaxWelcomeMessageLength);
			welcomeMessage = welcomeMessage.prefix(prevChar);
		}
		return welcomeMessage;
	}

	void MpLevelHandler::SetPlayerReady(PlayerType playerType, std::uint8_t team)
	{
		bool changingCharacter = _changingCharacterInLobby;
		_changingCharacterInLobby = false;

		if (_inGameLobby != nullptr) {
			_inGameLobby->Hide();
		}

		if (_isServer) {
			// Host re-picks a character mid-game: respawn the local player with the selected type directly.
			// (The initial host spawn doesn't use the lobby, so this only applies to a deliberate change.)
			if (changingCharacter) {
				Peer localPeer;
				std::shared_ptr<PeerDescriptor> localPeerDesc;
				for (auto& [playerPeer, peerDesc] : _networkManager->GetPeers()) {
					if (!peerDesc->RemotePeer && peerDesc->Player) {
						localPeer = playerPeer;
						localPeerDesc = peerDesc;
						break;
					}
				}
				// A racer who already finished can't rejoin the race, the same as a remote player
				if (localPeerDesc != nullptr && localPeerDesc->Player != nullptr && CanLeaveSpectateMode(localPeer, *localPeerDesc)) {
					localPeerDesc->PreferredPlayerType = playerType;
					if (team != NoPreferredTeam) {
						ChangePlayerTeam(localPeerDesc->Player, team, false);
					}
					SetPlayerSpectateMode(localPeerDesc->Player, SpectateMode::None);
				}
			}
			return;
		}

		if (changingCharacter) {
			// Already in the game (real player or spectator): ask the server to respawn us as the chosen character
			MemoryStream packet(6);
			packet.WriteVariableUint32(_lastSpawnedActorId);
			packet.WriteValue<std::uint8_t>((std::uint8_t)playerType);
			_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::PlayerChangeCharacter, packet);

			// The team is changed via a separate request (the player is already spawned)
			if (team != NoPreferredTeam) {
				RequestChangeTeam(team);
			}
			return;
		}

		MemoryStream packet(2);
		packet.WriteValue<std::uint8_t>((std::uint8_t)playerType);
		packet.WriteValue<std::uint8_t>(team);

		_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::PlayerReady, packet);
	}

	void MpLevelHandler::BroadcastLocalPlayerIdle(bool isIdle)
	{
		if (!_isServer || _isLocalSession) {
			return;
		}

		// Broadcast idle state to all other players
		for (auto* player : _players) {
			if (!IsLocalPlayer(player)) {
				continue;
			}

			MemoryStream packet(6);
			packet.WriteVariableUint32(player->_playerIndex);
			packet.WriteValue<std::uint8_t>(isIdle ? 0x01 : 0x00);
			packet.WriteVariableUint32(0);

			_networkManager->SendTo([this](const Peer& peer) {
				auto peerDesc = _networkManager->GetPeerDescriptor(peer);
				return (peerDesc && peerDesc->LevelState >= PeerLevelState::LevelSynchronized);
			}, NetworkChannel::Main, (std::uint8_t)ServerPacketType::MarkRemoteActorAsPlayer, packet);
		}
	}

	void MpLevelHandler::EndActivePoll()
	{
		// Only those in the game count, not the peers still joining or the server without a player of its own
		std::int32_t total = 0, votedYes = 0;
		for (auto& [playerPeer, peerDesc] : _networkManager->GetPeers()) {
			if (peerDesc->Player != nullptr) {
				total++;
				if (peerDesc->VotedYes) {
					votedYes++;
				}
			}
		}

		if (votedYes * 3 >= total * 2 && total >= 2) {
			SendMessageToAllPlayers(ServerMessage(ServerMessageType::PollAccepted));

			switch (_activePoll) {
				case VoteType::Restart: {
					if (IsPlaylistUsed()) {
						RestartPlaylist();
					} else {
						RestartRound({});
					}
					break;
				}
				case VoteType::ResetPoints: {
					ResetPeerPoints();
					break;
				}
				case VoteType::Skip: {
					if (!StartNextRound()) {
						RestartRound({});
					}
					break;
				}
				case VoteType::Kick: {
					// TODO
					break;
				}
			}
		} else {
			SendMessageToAllPlayers(ServerMessage(ServerMessageType::PollNotEnoughVotes));
		}

		_activePoll = VoteType::None;
	}

	bool MpLevelHandler::IsActorShownToClients(Actors::ActorBase* actor)
	{
		if (!actor->_renderer.IsDrawEnabled() || actor->_metadata == nullptr) {
			return false;
		}
#if defined(WITH_ANGELSCRIPT)
		// The clients draw what the script drew instead (see LevelScriptLoader::WriteObjectDraws()), nothing before its
		// behavior ran (TNT of a weapon of a script showed as TNT until the next update)
		if (Actors::IActorUpdateOverride* updateOverride = actor->GetUpdateOverride()) {
			return (updateOverride->HasUpdated() && updateOverride->IsDrawn());
		}
#endif
		return true;
	}

	bool MpLevelHandler::ActorShouldBeMirrored(Actors::ActorBase* actor)
	{
		// If actor has no animation, it's probably some special object (usually lights and ambient sounds)
		if (actor->_currentAnimation == nullptr && actor->_currentTransition == nullptr) {
			return true;
		}

		// List of objects that needs to be recreated on client-side instead of remoting
		return (runtime_cast<Actors::Environment::SteamNote>(actor) || runtime_cast<Actors::Solid::Pole>(actor) ||
				runtime_cast<Actors::Environment::SwingingVine>(actor) || runtime_cast<Actors::Environment::Cheshire>(actor) ||
				runtime_cast<Actors::Solid::Bridge>(actor) ||
				runtime_cast<Actors::Solid::MovingPlatform>(actor) || runtime_cast<Actors::Solid::PinballBumper>(actor) ||
				runtime_cast<Actors::Solid::PinballPaddle>(actor) || runtime_cast<Actors::Solid::SpikeBall>(actor));
	}

	std::int32_t MpLevelHandler::GetTreasureWeight(std::uint8_t gemType)
	{
		switch (gemType) {
			default:
			case 0: // Red (+1)
				return 1;
			case 1: // Green (+5)
				return 5;
			case 2: // Blue (+10)
				return 10;
			case 3: // Purple
				return 1;
		}
	}

	void MpLevelHandler::ApplyInitialHealth(Actors::Player* player)
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		if (serverConfig.InitialPlayerHealth > 0) {
			player->_health = serverConfig.InitialPlayerHealth;
		} else if (PlayerShouldHaveUnlimitedHealth(serverConfig.GameMode)) {
			player->_health = INT32_MAX;
			return;
		} else {
			player->_health = GetDefaultPlayerHealth();
		}
		// Respawning restores the max health
		player->_maxHealth = player->_health;
	}

	bool MpLevelHandler::PlayerShouldHaveUnlimitedHealth(MpGameMode gameMode)
	{
		return (gameMode == MpGameMode::Race || gameMode == MpGameMode::TeamRace ||
				gameMode == MpGameMode::TreasureHunt || gameMode == MpGameMode::TeamTreasureHunt);
	}

	void MpLevelHandler::InitializeValidateAssetsPacket(MemoryStream& packet)
	{
		packet.ReserveCapacity(4 + _requiredAssets.size() * 64);
		packet.WriteVariableUint32((std::uint32_t)_requiredAssets.size());

		for (std::uint32_t i = 0; i < (std::uint32_t)_requiredAssets.size(); i++) {
			const auto& asset = _requiredAssets[i];
			packet.WriteValue<std::uint8_t>((std::uint8_t)asset.Type);
			packet.WriteVariableUint32((std::uint32_t)asset.Path.size());
			packet.Write(asset.Path.data(), (std::int64_t)asset.Path.size());
		}
	}

	void MpLevelHandler::InitializeLoadLevelPacket(MemoryStream& packet)
	{
		auto& serverConfig = _networkManager->GetServerConfiguration();

		std::uint32_t flags = 0;
		if (_isReforged) {
			flags |= 0x01;
		}
		if (serverConfig.AllowLedgeClimb) {
			flags |= 0x02;
		}
		if (serverConfig.Elimination) {
			flags |= 0x04;
		}
		if (serverConfig.EnableSpectate) {
			flags |= 0x08;
		}
		// The RESOLVED value, so a client does not have to know whether it was configured or inferred
		if (IsPlayerStackingEnabled()) {
			flags |= 0x10;
		}
		if (IsExtendedViewAllowed()) {
			flags |= 0x20;
		}

		packet.ReserveCapacity(29 + _levelName.size());
		packet.WriteVariableUint32(flags);
		packet.WriteValue<std::uint8_t>((std::uint8_t)_levelState);
		packet.WriteValue<std::uint8_t>((std::uint8_t)serverConfig.GameMode);
		packet.WriteValue<std::uint8_t>((std::uint8_t)/*levelInit.LastExitType*/0);	// TODO: LastExitType
		packet.WriteVariableUint32(_levelName.size());
		packet.Write(_levelName.data(), _levelName.size());
		packet.WriteVariableInt32(serverConfig.InitialPlayerHealth);
		packet.WriteVariableUint32(serverConfig.MaxGameTimeSecs);
		packet.WriteVariableUint32(serverConfig.TotalKills);
		packet.WriteVariableUint32(serverConfig.TotalLaps);
		packet.WriteVariableUint32(serverConfig.TotalTreasureCollected);
		packet.WriteValue<std::uint8_t>(serverConfig.AllowedPlayerTypes);
		packet.WriteVariableUint32(_levelNumber);
#if defined(WITH_ANGELSCRIPT)
		// By their numbers, an empty name for one that doesn't run
		std::uint32_t mutatorCount = 0;
		for (std::int32_t i = 1; _scripts != nullptr && i < _scripts->GetModuleCount(); i++) {
			if (_scripts->IsModuleLoaded(i)) {
				mutatorCount = std::max(mutatorCount, _scripts->GetMutator(i).ID);
			}
		}
		if (mutatorCount != 0) {
			packet.WriteVariableUint32(mutatorCount);
			for (std::uint32_t id = 1; id <= mutatorCount; id++) {
				StringView name;
				for (std::int32_t i = 1; i < _scripts->GetModuleCount(); i++) {
					if (_scripts->GetMutator(i).ID == id && _scripts->IsModuleLoaded(i)) {
						name = _scripts->GetMutator(i).Name;
					}
				}
				packet.WriteVariableUint32((std::uint32_t)name.size());
				if (!name.empty()) {
					packet.Write(name.data(), (std::int64_t)name.size());
				}
			}
		}
#endif
	}

	void MpLevelHandler::InitializeLevelStatePacket(MemoryStream& packet) const
	{
		packet.ReserveCapacity(12);
		packet.WriteValue<std::uint8_t>((std::uint8_t)LevelPropertyType::State);
		packet.WriteValue<std::uint8_t>((std::uint8_t)_levelState);
		packet.WriteVariableInt32(_levelState == LevelState::WaitingForMinPlayers
			? _waitingForPlayerCount : (std::int32_t)(_gameTimeLeft * 100.0f));
		packet.WriteValueAsLE<float>(_elapsedFrames);
	}

	void MpLevelHandler::InitializeOvertimePacket(MemoryStream& packet) const
	{
		packet.ReserveCapacity(16);
		packet.WriteValue<std::uint8_t>((std::uint8_t)LevelPropertyType::Overtime);
		packet.WriteVariableInt32((std::int32_t)(_overtimeTimeLeft * 100.0f));
		packet.WriteValue<std::uint8_t>(_modeOvertime ? 1 : 0);
		packet.WriteVariableUint32(_overtimeScoreCap);
	}

	void MpLevelHandler::InitializeWaterLevelPacket(MemoryStream& packet) const
	{
		packet.ReserveCapacity(9);
		packet.WriteValue<std::uint8_t>((std::uint8_t)LevelPropertyType::WaterLevel);
		packet.WriteValueAsLE<float>(_waterLevel);
		packet.WriteValueAsLE<float>(_waterLevelTarget);
	}

	void MpLevelHandler::SendPlayerStatsToPeer(MpPlayer* player)
	{
		const auto& serverConfig = _networkManager->GetServerConfiguration();
		auto peerDesc = player->GetPeerDescriptor();
		auto send = [this, player, &peerDesc](PlayerPropertyType type, std::uint32_t value, std::uint32_t total) {
			MemoryStream packet(16);
			packet.WriteValue<std::uint8_t>((std::uint8_t)type);
			packet.WriteVariableUint32(player->_playerIndex);
			packet.WriteVariableUint32(value);
			packet.WriteVariableUint32(total);
			_networkManager->SendTo(peerDesc->RemotePeer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::PlayerSetProperty, packet);
		};
		send(PlayerPropertyType::Points, peerDesc->Points, serverConfig.TotalPlayerPoints);
		send(PlayerPropertyType::Deaths, peerDesc->Deaths, 0);
		send(PlayerPropertyType::Kills, peerDesc->Kills, 0);
		send(PlayerPropertyType::Laps, peerDesc->Laps, serverConfig.TotalLaps);
		send(PlayerPropertyType::TreasureCollected, peerDesc->TreasureCollected, 0);
	}

	void MpLevelHandler::InitializeMarkRemoteActorAsPlayerPacket(MemoryStream& packet, std::uint32_t playerIndex, const PeerDescriptor& peerDesc)
	{
		bool isIdle = false;
		if (auto* remotePlayer = runtime_cast<RemotePlayerOnServer>(peerDesc.Player)) {
			isIdle = ((remotePlayer->Flags & (RemotePlayerOnServer::PlayerFlags::InMenu | RemotePlayerOnServer::PlayerFlags::InConsole)) != RemotePlayerOnServer::PlayerFlags::None);
		}

		packet.ReserveCapacity(20 + peerDesc.PlayerName.size());
		packet.WriteVariableUint32(playerIndex);
		packet.WriteValue<std::uint8_t>(0x02 | 0x04 | (isIdle ? 0x01 : 0)); // HasFurColor | HasTeam | Idle
		packet.WriteVariableUint32((std::uint32_t)peerDesc.PlayerName.size());
		packet.Write(peerDesc.PlayerName.data(), (std::uint32_t)peerDesc.PlayerName.size());
		packet.WriteValueAsLE<std::uint32_t>(peerDesc.FurColor);
		packet.WriteValue<std::uint8_t>(peerDesc.Team);
		packet.WriteVariableUint32(peerDesc.ClientID);
	}

	void MpLevelHandler::InitializeCreateRemoteActorPacket(MemoryStream& packet, std::uint32_t actorId, Actors::ActorBase* actor)
	{
		// An object only a script has has no sprite of the game, the clients draw what the script drew for it
		String metadataPath = (actor->_metadata != nullptr ? String(fs::FromNativeSeparators(actor->_metadata->Path)) : String());

		std::uint8_t flags = 0;
		if (runtime_cast<Actors::Player>(actor) != nullptr ? actor->_renderer.IsDrawEnabled() : IsActorShownToClients(actor)) {
			flags |= 0x04;
		}
		if (actor->_renderer.AnimPaused) {
			flags |= 0x08;
		}
		if (actor->_renderer.IsFlippedX()) {
			flags |= 0x10;
		}
		if (actor->_renderer.IsFlippedY()) {
			flags |= 0x20;
		}

		// The remoted `ActorState::Illuminated` is what makes an observer reproduce the orbiting light swarm on its
		// own instead of being told about two dozen constantly moving lights. It's the generic per-event
		// "Illuminate" flag though (see `Events::EventMap::ReadEvents()`), so it's cleared for every object that
		// doesn't actually act on it - otherwise an event authored with it would glow on every client while
		// emitting nothing on the server. The object answers for itself rather than being recognized by type
		// here, so this stays out of the business of knowing which gameplay classes exist.
		Actors::ActorState state = actor->_state;
		bool isIlluminated = (actor->IsIlluminatedStateRemoted() && actor->GetState(Actors::ActorState::Illuminated));
#if defined(WITH_ANGELSCRIPT)
		// The light of an object a level script drives is the script's and can change, it's sent with its lights, the swarm too
		if (Actors::IActorUpdateOverride* updateOverride = actor->GetUpdateOverride()) {
			isIlluminated = (isIlluminated && !updateOverride->OwnsLights());
		}
#endif
		if (isIlluminated) {
			state |= Actors::ActorState::Illuminated;
		} else {
			state &= ~Actors::ActorState::Illuminated;
		}

		packet.ReserveCapacity(37 + MaxRemotedLightsSize + metadataPath.size());

		packet.WriteVariableUint32(actorId);
		packet.WriteValue<std::uint8_t>(flags);
		packet.WriteVariableInt32((std::int32_t)actor->_pos.X);
		packet.WriteVariableInt32((std::int32_t)actor->_pos.Y);
		packet.WriteVariableInt32((std::int32_t)actor->_renderer.GetLayer());
		packet.WriteVariableUint32((std::uint32_t)state);
		packet.WriteVariableUint32((std::uint32_t)metadataPath.size());
		packet.Write(metadataPath.data(), (std::uint32_t)metadataPath.size());
		packet.WriteVariableUint32((std::uint32_t)(actor->_currentTransition != nullptr ? actor->_currentTransition->State
			: (actor->_currentAnimation != nullptr ? actor->_currentAnimation->State : AnimState::Idle)));

		float rotation = actor->_renderer.GetRotation();
		if (rotation < 0.0f) rotation += fRadAngle360;
		packet.WriteValueAsLE<std::uint16_t>((std::uint16_t)(rotation * UINT16_MAX / fRadAngle360));
		Vector2f scale = actor->_renderer.GetScale();
		packet.WriteValueAsLE<std::uint16_t>((std::uint16_t)Half{scale.X});
		packet.WriteValueAsLE<std::uint16_t>((std::uint16_t)Half{scale.Y});
		packet.WriteValue<std::uint8_t>((std::uint8_t)actor->_renderer.GetRendererType());
		packet.WriteValue<std::uint8_t>((std::uint8_t)actor->_renderer.GetBlendingPreset());

		// The periodic update only resends lights that changed, so a newly created actor (and a peer that just
		// joined, which gets one of these for every actor already in the level) needs the current state here
		SmallVector<LightEmitter, MaxRemotedLights> lights;
		actor->EmitRemotedLights(lights);

		SmallVector<std::uint8_t, MaxRemotedLightsSize> lightBlock;
		EncodeRemotedLights(lightBlock, actor->_pos, lights, HasScriptLightSwarm(actor));
		packet.Write(lightBlock.data(), (std::uint32_t)lightBlock.size());
	}

#if defined(DEATH_DEBUG) && defined(WITH_IMGUI)
	void MpLevelHandler::ShowDebugWindow()
	{
		// A dedicated server has no ImGui
		if (ImGui::GetCurrentContext() == nullptr) {
			return;
		}

		const float appWidth = theApplication().GetWidth();

		//const ImVec2 windowPos = ImVec2(appWidth * 0.5f, ImGui::GetIO().DisplaySize.y - Margin);
		//const ImVec2 windowPosPivot = ImVec2(0.5f, 1.0f);
		//ImGui::SetNextWindowPos(windowPos, ImGuiCond_FirstUseEver, windowPosPivot);
		ImGui::Begin("Multiplayer Debug", nullptr);

		ImGui::PlotLines("Update Packet Size", _updatePacketSize, PlotValueCount, _plotIndex, nullptr, 0.0f, _updatePacketMaxSize, ImVec2(appWidth * 0.2f, 40.0f));
		ImGui::SameLine(600.0f);
		ImGui::Text("%.0f bytes", _updatePacketSize[_plotIndex]);

		ImGui::PlotLines("Update Packet Size Compressed", _compressedUpdatePacketSize, PlotValueCount, _plotIndex, nullptr, 0.0f, _updatePacketMaxSize, ImVec2(appWidth * 0.2f, 40.0f));
		ImGui::SameLine(600.0f);
		ImGui::Text("%.0f bytes", _compressedUpdatePacketSize[_plotIndex]);

		ImGui::Separator();

		ImGui::PlotLines("Actors", _actorsCount, PlotValueCount, _plotIndex, nullptr, 0.0f, _actorsMaxCount, ImVec2(appWidth * 0.2f, 40.0f));
		ImGui::SameLine(600.0f);
		ImGui::Text("%.0f", _actorsCount[_plotIndex]);

		ImGui::PlotLines("Remote Actors", _remoteActorsCount, PlotValueCount, _plotIndex, nullptr, 0.0f, _actorsMaxCount, ImVec2(appWidth * 0.2f, 40.0f));
		ImGui::SameLine(600.0f);
		ImGui::Text("%.0f", _remoteActorsCount[_plotIndex]);

		ImGui::PlotLines("Mirrored Actors", _mirroredActorsCount, PlotValueCount, _plotIndex, nullptr, 0.0f, _actorsMaxCount, ImVec2(appWidth * 0.2f, 40.0f));
		ImGui::SameLine(600.0f);
		ImGui::Text("%.0f", _mirroredActorsCount[_plotIndex]);

		ImGui::PlotLines("Remoting Actors", _remotingActorsCount, PlotValueCount, _plotIndex, nullptr, 0.0f, _actorsMaxCount, ImVec2(appWidth * 0.2f, 40.0f));
		ImGui::SameLine(600.0f);
		ImGui::Text("%.0f", _remotingActorsCount[_plotIndex]);

		ImGui::Text("Last spawned ID: %u", _lastSpawnedActorId);

		ImGui::SeparatorText("Peers");

		ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Reorderable | ImGuiTableFlags_Hideable | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_BordersInner | ImGuiTableFlags_NoPadOuterX;
		if (ImGui::BeginTable("peers", 9, flags, ImVec2(0.0f, 0.0f))) {
			ImGui::TableSetupColumn("Peer");
			ImGui::TableSetupColumn("Player Index");
			ImGui::TableSetupColumn("State");
			ImGui::TableSetupColumn("Ping");
			ImGui::TableSetupColumn("Last Updated");
			ImGui::TableSetupColumn("X");
			ImGui::TableSetupColumn("Y");
			ImGui::TableSetupColumn("Flags");
			ImGui::TableSetupColumn("Pressed");
			ImGui::TableHeadersRow();
			
			for (auto& [peer, desc] : _networkManager->GetPeers()) {
				ImGui::TableNextRow();

				ImGui::TableSetColumnIndex(0);
				ImGui::Text("0x%08x", peer.GetId());

				ImGui::TableSetColumnIndex(1);
				ImGui::Text("%u", desc->Player != nullptr ? desc->Player->GetPlayerIndex() : -1);

				ImGui::TableSetColumnIndex(2);
				ImGui::Text("%u", _networkManager->GetRoundTripTimeMs(desc->RemotePeer));

				ImGui::TableSetColumnIndex(3);
				ImGui::Text("%u", desc->LastUpdated);

				ImGui::TableSetColumnIndex(4);
				ImGui::Text("%u", desc->RemotePeer);

				ImGui::TableSetColumnIndex(5);
				ImGui::Text("%.2f", desc->Player != nullptr ? desc->Player->GetPos().X : -1.0f);

				ImGui::TableSetColumnIndex(6);
				ImGui::Text("%.2f", desc->Player != nullptr ? desc->Player->GetPos().Y : -1.0f);

				if (auto* remotePlayerOnServer = runtime_cast<RemotePlayerOnServer>(desc->Player)) {
					ImGui::TableSetColumnIndex(7);
					ImGui::Text("0x%02x", remotePlayerOnServer->Flags);

					ImGui::TableSetColumnIndex(8);
					ImGui::Text("0x%04x", remotePlayerOnServer->PressedKeys);
				}
			}
			ImGui::EndTable();
		}

		ImGui::End();
	}
#endif
}

#endif
