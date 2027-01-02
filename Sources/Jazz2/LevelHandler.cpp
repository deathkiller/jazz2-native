#include "LevelHandler.h"
#include "ContentResolver.h"
#include "PreferencesCache.h"
#include "Formats/LevelTextsChunk.h"
#include "Rendering/DynamicSplitscreen.h"
#include "Rendering/PlayerViewport.h"
#include "Rendering/WaterRenderer.h"
#include "UI/DiscordRpcClient.h"
#include "UI/HUD.h"
#include "UI/InGameConsole.h"
#include "UI/Menu/InGameMenu.h"
#include "../Main.h"

#if defined(WITH_ANGELSCRIPT)
#	include "Scripting/LevelScriptLoader.h"
#endif

#include "../nCine/MainApplication.h"
#include "../nCine/ServiceLocator.h"
#include "../nCine/tracy.h"
#if defined(DEATH_TARGET_DREAMCAST)
#	include "../nCine/Backends/Dc/DcPlatform.h"
#endif
#include "../nCine/Base/Random.h"
#include "../nCine/Graphics/Camera.h"
#include "../nCine/Graphics/Texture.h"
#include "../nCine/Graphics/Viewport.h"
#include "../nCine/Input/JoyMapping.h"

#include "Actors/Player.h"
#include "Actors/SolidObjectBase.h"
#include "Actors/Enemies/Bosses/BossBase.h"
#include "Actors/Environment/IceBlock.h"

#if defined(WITH_PHYSICS_PROBE)
#	include "Tests/Physics/PhysicsProbe.h"
#endif
#if defined(WITH_EDITOR)
#	include "Editor/Runtime/PlayTestDebug.h"
#endif

#include <float.h>

#include <Containers/StaticArray.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Core/I18n.h>
#include <IO/MemoryStream.h>
#include <Utf8.h>

using namespace nCine;
using namespace Jazz2::Tiles;

namespace Jazz2
{
	namespace
	{
		bool IsScreenDithered()
		{
#if defined(RHI_CAP_POSTPROCESSING) && !defined(RHI_LOW_POWER_GPU)
			return (PreferencesCache::Dithering == DitheringScope::Screen);
#else
			return false;
#endif
		}
	}

	namespace Resources
	{
		static constexpr AnimState Snow = (AnimState)0;
		static constexpr AnimState Rain = (AnimState)1;
	}

	using namespace Jazz2::Resources;

	namespace
	{
		// Version of the level state snapshot format, snapshots are also stored in resumable states. Object states
		// aren't versioned, so only the current version is accepted.
		constexpr std::uint16_t LevelStateVersion = 4;
		// Flag of a level state left through a secret exit, the secret level returns to it from any level exit
		constexpr std::uint8_t LevelStateLeftBySecretExit = 0x08;
		// Flag of a level state whose coins a bonus warp turned into gems
		constexpr std::uint8_t LevelStateCoinsTransmuted = 0x10;

		void WriteSnapshotString(Stream& dest, StringView value)
		{
			dest.WriteVariableUint32((std::uint32_t)value.size());
			dest.Write(value.data(), (std::int64_t)value.size());
		}

		// Bytes left in a stream, or INT64_MAX while its size isn't known (a stream being decompressed)
		std::int64_t GetRemainingBytes(const Stream& src)
		{
			std::int64_t size = src.GetSize();
			return (size >= 0 ? std::max<std::int64_t>(size - src.GetPosition(), 0) : INT64_MAX);
		}

		String ReadSnapshotString(Stream& src)
		{
			std::uint32_t size = src.ReadVariableUint32();
			if (std::int64_t(size) > GetRemainingBytes(src)) {
				return {};
			}
			String value(NoInit, size);
			if (src.Read(value.data(), size) != std::int64_t(size)) {
				return {};
			}
			return value;
		}

		void WriteSnapshotData(Stream& dest, const LevelStateSnapshot* data)
		{
			std::uint32_t size = (data != nullptr ? (std::uint32_t)data->size() : 0);
			dest.WriteVariableUint32(size);
			if (size > 0) {
				dest.Write(data->data(), size);
			}
		}

		bool ReadSnapshotData(Stream& src, LevelStateSnapshot& data)
		{
			// Read in pieces, a damaged size can't take more memory than the stream has
			constexpr std::uint32_t ChunkSize = 64 * 1024;
			std::uint32_t size = src.ReadVariableUint32();
			data.clear();
			if (std::int64_t(size) > GetRemainingBytes(src)) {
				return false;
			}
			while (data.size() < size) {
				std::size_t offset = data.size();
				std::uint32_t chunkSize = std::min<std::uint32_t>(size - std::uint32_t(offset), ChunkSize);
				data.resize_for_overwrite(offset + chunkSize);
				if (src.Read(data.data() + offset, chunkSize) != std::int64_t(chunkSize)) {
					data.clear();
					return false;
				}
			}
			return true;
		}

		void AssignSnapshotData(LevelStateSnapshot& data, const MemoryStream& stream)
		{
			const std::uint8_t* buffer = stream.GetBuffer();
			data.assign(buffer, buffer + stream.GetSize());
		}

		void ReadSnapshotStrings(Stream& src, SmallVectorImpl<String>& values)
		{
			std::uint32_t count = src.ReadVariableUint32();
			values.clear();
			values.reserve(std::min<std::uint32_t>(count, 64));
			for (std::uint32_t i = 0; i < count; i++) {
				// Each one takes at least a byte, nothing more is read at the end of the stream
				std::int64_t position = src.GetPosition();
				String value = ReadSnapshotString(src);
				if (src.GetPosition() == position) {
					break;
				}
				values.push_back(Death::move(value));
			}
		}

		bool IsLevelStateVersionSupported(std::uint16_t version)
		{
			return (version == LevelStateVersion);
		}

		String ReadLevelStateName(const LevelStateSnapshot& state)
		{
			MemoryStream src(state.data(), (std::int64_t)state.size());
			if (!IsLevelStateVersionSupported(src.ReadValueAsLE<std::uint16_t>())) {
				return {};
			}
			return ReadSnapshotString(src);
		}

		bool IsLevelStateLeftBySecretExit(const LevelStateSnapshot& state)
		{
			MemoryStream src(state.data(), (std::int64_t)state.size());
			if (!IsLevelStateVersionSupported(src.ReadValueAsLE<std::uint16_t>())) {
				return false;
			}
			std::uint32_t nameLength = src.ReadVariableUint32();
			src.Seek(nameLength + 1, SeekOrigin::Current);
			return ((src.ReadValue<std::uint8_t>() & LevelStateLeftBySecretExit) != 0);
		}
	}

#if defined(WITH_AUDIO)
	class AudioBufferPlayerForSplitscreen : public AudioBufferPlayer
	{
		DEATH_RUNTIME_OBJECT(AudioBufferPlayer);

	public:
		explicit AudioBufferPlayerForSplitscreen(AudioBuffer* audioBuffer, ArrayView<std::unique_ptr<Rendering::PlayerViewport>> viewports);

		Vector3f GetAdjustedPosition(IAudioDevice& device, const Vector3f& pos, bool isSourceRelative, bool isAs2D) override;

		void UpdatePosition();
		void UpdateViewports(ArrayView<std::unique_ptr<Rendering::PlayerViewport>> viewports);

	private:
		ArrayView<std::unique_ptr<Rendering::PlayerViewport>> _viewports;
	};

	AudioBufferPlayerForSplitscreen::AudioBufferPlayerForSplitscreen(AudioBuffer* audioBuffer, ArrayView<std::unique_ptr<Rendering::PlayerViewport>> viewports)
		: AudioBufferPlayer(audioBuffer), _viewports(viewports)
	{
	}

	Vector3f AudioBufferPlayerForSplitscreen::GetAdjustedPosition(IAudioDevice& device, const Vector3f& pos, bool isSourceRelative, bool isAs2D)
	{
		if (isSourceRelative || isAs2D) {
			return AudioBufferPlayer::GetAdjustedPosition(device, pos, isSourceRelative, isAs2D);
		}

		std::size_t minIndex = 0;
		float minDistance = FLT_MAX;

		for (std::size_t i = 0; i < _viewports.size(); i++) {
			float distance = (pos.ToVector2() - _viewports[i]->_cameraPos).SqrLength();
			if (minDistance > distance) {
				minDistance = distance;
				minIndex = i;
			}
		}

		Vector3f relativePos = (pos - Vector3f(_viewports[minIndex]->_cameraPos, 0.0f));
		return AudioBufferPlayer::GetAdjustedPosition(device, relativePos, false, false);
	}

	void AudioBufferPlayerForSplitscreen::UpdatePosition()
	{
		if (_state != PlayerState::Playing || GetFlags(PlayerFlags::SourceRelative) || GetFlags(PlayerFlags::As2D)) {
			return;
		}

		IAudioDevice& device = theServiceLocator().GetAudioDevice();
		SetPositionInternal(GetAdjustedPosition(device, _position, false, false));
	}

	void AudioBufferPlayerForSplitscreen::UpdateViewports(ArrayView<std::unique_ptr<Rendering::PlayerViewport>> viewports)
	{
		_viewports = viewports;
	}
#endif

	LevelHandler::LevelHandler(IRootController* root)
		: _root(root),
#if defined(RHI_CAP_SHADERS) && defined(RHI_CAP_FRAMEBUFFERS)
			_lightingMeshShader(nullptr), _blurShader(nullptr), _downsampleShader(nullptr),
#endif
			_combineShader(nullptr), _combineWithWaterShader(nullptr), _waterShader(nullptr), _hudOverlayActive(false), _rescalesViews(false),
			_difficulty(GameDifficulty::Default), _weatherType(WeatherType::None), _nextLevelType(ExitType::None),
			_nextLevelTime(0.0f), _isReforged(false), _cheatsUsed(false), _checkpointCreated(false),
			_coinsTransmuted(false), _waterLevelTarget(FLT_MAX), _waterChangeSpeed(WaterLevelSpeed), _eventSpawner(this), _maxWorldViewSize(DefaultWidth, DefaultHeight), _viewTransitionFromHeight(0),
			_elapsedMillisecondsBegin(0), _elapsedFrames(0.0f), _checkpointFrames(0.0f),
			_waterLevel(FLT_MAX), _playerWaterLevel(0.0f), _waterColorTop(DefaultWaterColor), _waterColorBottom(DefaultWaterColor),
			_playerWaterLevelSet(false), _waterHidden(false), _waterLayer(Formats::LevelSettingsChunk::WaterInFront),
			_waterInteraction(WaterInteraction::Swim), _waterLighting(Formats::LevelSettingsChunk::WaterLighting::None),
			_waterFullLight(false),
#if defined(WITH_AUDIO)
			_musicStartDelay(0), _sfxEcho(0.0f),
#endif
			_gamepadCount(0), _endsAfterBoss(false), _activatingRestoredActors(false), _checkpointSnapshotPending(false), _pressedKeys(ValueInit, (std::size_t)Keys::Count),
			_overrideActions(0), _overrideMovement(0.0f, 0.0f)
#if defined(WITH_ADMIN_PANEL)
			, _wasInputTaken(false)
#endif
	{
	}

	LevelHandler::~LevelHandler()
	{
		ReleaseScripts();
		_players.clear();

		// Remove nodes from UpscaleRenderPass
		for (auto& viewport : _assignedViewports) {
			// Not created in a headless run
			if (viewport->_combineRenderer != nullptr) {
				viewport->_combineRenderer->SetParent(nullptr);
			}
#if defined(WITH_DYNAMIC_SPLITSCREEN)
			viewport->_rescalePass = nullptr;
#endif
		}
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		_dynamicSplitscreen = nullptr;
#endif
		// Not created if the level failed to load
		if (_hud != nullptr) {
			_hud->SetParent(nullptr);
		}
		if (_console != nullptr) {
			_console->SetParent(nullptr);
		}
#if defined(WITH_EDITOR)
		if (_playTestDebug != nullptr) {
			_playTestDebug->DetachOverlay();
		}
#endif

		TracyPlot("Actors", 0LL);
	}

	LevelHandler::AcquiredWeaponAssets::~AcquiredWeaponAssets()
	{
		for (const String& path : Images) {
			ContentResolver::Get().ReleaseWeaponImage(path);
		}
		for (const String& identifier : Sounds) {
			ContentResolver::Get().ReleaseWeaponSound(identifier);
		}
	}

	void LevelHandler::ReleaseScripts()
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts == nullptr) {
			return;
		}
		// Actors made by the script hold its objects, they go first, as the members would
		_players.clear();
		_actors.clear();
		_scripts = nullptr;
#endif
	}

	bool LevelHandler::Initialize(const LevelInitialization& levelInit)
	{
		ZoneScopedC(0x4876AF);

		if (levelInit.RestoreLevelState != nullptr) {
			// Returning from a special level, the level is restored exactly as it was left
			return InitializeFromLevelState(*levelInit.RestoreLevelState, levelInit);
		}

		_levelName = levelInit.LevelName;
		_difficulty = levelInit.Difficulty;
		_isReforged = levelInit.IsReforged;
		_cheatsUsed = levelInit.CheatsUsed;
		_elapsedMillisecondsBegin = levelInit.ElapsedMilliseconds;

		auto& resolver = ContentResolver::Get();
		// Scoped, because both overloads return early when the level cannot be loaded - see LoadingScope
		ContentResolver::LoadingScope loadingScope(resolver);

#if defined(RHI_CAP_POSTPROCESSING)
		// Only the post-processing combine samples it (see CombineRenderer); the direct tier never binds it,
		// so an RGBA8 64x64 would sit there for the whole level without ever being read
		_noiseTexture = resolver.GetNoiseTexture();
#endif

		_rootNode = CreateRootNode();
		_rootNode->SetVisitOrderState(SceneNode::VisitOrderState::Disabled);

		_console = std::make_unique<UI::InGameConsole>(this);

		LevelDescriptor descriptor;
		if (!LoadLevel(descriptor)) {
			LOGE("Cannot load level \"{}\"", _levelName);
			// The previous level can still be running and it isn't asked for its resources
			loadingScope.Cancel();
			return false;
		}

		// TRANSLATORS: Debug message in the console when a level is loaded, {} is level name
		_console->WriteLine(UI::MessageLevel::Debug, _f("Level \"{}\" initialized", descriptor.DisplayName));

		AttachComponents(Death::move(descriptor));
		SpawnPlayers(levelInit);		

		// The level was entered from another one, which the player returns to once this special level is completed
		_returnLevelState = levelInit.ReturnLevelState;

		// Behind the loading screen, where a sheet read costs nothing visible (see the implementation)
		resolver.PreloadDeferredAnimations();

		OnInitialized();

		return true;
	}

	void LevelHandler::OnInitialized()
	{
		auto& resolver = ContentResolver::Get();
		_commonResources = resolver.RequestMetadata("Common/Scenery"_s);
		resolver.PreloadMetadataAsync("Common/Explosions"_s);

		_eventMap->PreloadEventsAsync();

		InitializeRumbleEffects();
		UpdateRichPresence();

		_console->OnInitialized();

#if defined(DEATH_DEBUG)
		Actors::ActorBase::CheckPersistentTypes();

		// Run on the first frame, once the viewports exist (see OnBeginFrame())
		const AppConfiguration& config = theApplication().GetAppConfiguration();
		for (std::int32_t i = 0; i + 1 < config.GetArgc(); i++) {
			if (config.GetArgv(i) == "/console"_s) {
				_debugStartupCommands.emplace_back(config.GetArgv(i + 1));
				i++;
			}
		}
#endif

#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			_scripts->OnLevelLoad();
		}
#endif
	}

	Events::EventSpawner* LevelHandler::EventSpawner()
	{
		return &_eventSpawner;
	}

	Events::EventMap* LevelHandler::EventMap()
	{
		return _eventMap.get();
	}

	Tiles::TileMap* LevelHandler::TileMap()
	{
		return _tileMap.get();
	}

	Effects::EffectSystem* LevelHandler::GetEffects()
	{
		return (_effects != nullptr && PreferencesCache::VolumetricEffects ? _effects.get() : nullptr);
	}

	bool LevelHandler::IsNearView(Vector2f pos) const
	{
		constexpr float Margin = 240.0f;

		for (const auto& viewport : _assignedViewports) {
			if (viewport->IsInCell()) {
				Rectf area = viewport->GetVisibleArea();
				if (viewport->IsShown() && pos.X >= area.X - Margin && pos.X <= area.X + area.W + Margin &&
					pos.Y >= area.Y - Margin && pos.Y <= area.Y + area.H + Margin) {
					return true;
				}
				continue;
			}

			Vector2f reach = viewport->GetWorldViewSize() * 0.5f + Vector2f(Margin, Margin);
			Vector2f distance = pos - viewport->GetCameraCenter();
			if (std::abs(distance.X) <= reach.X && std::abs(distance.Y) <= reach.Y) {
				return true;
			}
		}
		return false;
	}

	GameDifficulty LevelHandler::GetDifficulty() const
	{
		return _difficulty;
	}

	bool LevelHandler::IsLocalSession() const
	{
		return true;
	}

	bool LevelHandler::IsServer() const
	{
		return true;
	}

	bool LevelHandler::IsPausable() const
	{
		return true;
	}

	bool LevelHandler::IsReforged() const
	{
		return _isReforged;
	}

	bool LevelHandler::IsLedgeClimbEnabled(const Actors::Player* player) const
	{
		return PreferencesCache::EnableLedgeClimb;
	}

	std::uint32_t LevelHandler::GetPlayerFurColor(const Actors::Player* player, std::uint32_t furColor) const
	{
		return furColor;
	}

	CharacterProfile LevelHandler::GetCharacterProfile(PlayerType type) const
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			return _scripts->GetCharacterProfile(type);
		}
#endif
		return CharacterProfile::GetDefault(type);
	}

	bool LevelHandler::WarpsTransmuteCoins() const
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			return _scripts->WarpsTransmuteCoins();
		}
#endif
		return _levelSettings.WarpsTransmuteCoins;
	}

	bool LevelHandler::AreCoinsTransmuted() const
	{
		return _coinsTransmuted;
	}

	void LevelHandler::TransmuteCoins()
	{
		// The original does it in a single player game only
		if (IsLocalSession() && CanActivateSugarRush() && _players.size() == 1) {
			_coinsTransmuted = true;
		}
	}

	void LevelHandler::ApplyLevelSettings(const Formats::LevelSettingsChunk::Settings& settings)
	{
		using Formats::LevelSettingsChunk;

		_levelSettings = settings;
		if (settings.HasWaterColors) {
			_waterColorTop = Vector3f(settings.WaterColorTop[0], settings.WaterColorTop[1], settings.WaterColorTop[2]) / 255.0f;
			_waterColorBottom = Vector3f(settings.WaterColorBottom[0], settings.WaterColorBottom[1], settings.WaterColorBottom[2]) / 255.0f;
		} else {
			_waterColorTop = DefaultWaterColor;
			_waterColorBottom = DefaultWaterColor;
		}
		_waterInteraction = (settings.Movement == LevelSettingsChunk::WaterMovement::LowGravity ? WaterInteraction::LowGravity : WaterInteraction::Swim);
		_waterLighting = settings.Lighting;
		_waterChangeSpeed = settings.WaterChangeSpeed / 70.0f;
		SetWaterLayer(settings.WaterLayer);
	}

	void LevelHandler::SetWaterLayer(std::int32_t layerIndex)
	{
		using Formats::LevelSettingsChunk;

		_waterHidden = (layerIndex == LevelSettingsChunk::WaterHidden);
		_waterLayer = (layerIndex >= 0 ? layerIndex : LevelSettingsChunk::WaterInFront);
		// The copy of the scene the water is drawn over is allocated with the viewports, only once a level needs it
		if (MayDrawWaterInScene() && !_assignedViewports.empty() && !_assignedViewports[0]->HasWaterPasses()) {
			CommitViewports();
		}
	}

	std::uint16_t LevelHandler::GetWaterDepth() const
	{
		if (_waterHidden || _waterLayer < 0 || _waterShader == nullptr || _tileMap == nullptr) {
			return 0;
		}
		return _tileMap->GetDepthInFrontOfLayer(_waterLayer);
	}

	bool LevelHandler::MayDrawWaterInScene() const
	{
		return (!_waterHidden && _waterLayer >= 0);
	}

	WaterInteraction LevelHandler::GetWaterInteraction() const
	{
		return _waterInteraction;
	}

	bool LevelHandler::CanActivateSugarRush() const
	{
		return true;
	}

	bool LevelHandler::CanEventDisappear(EventType eventType) const
	{
		return true;
	}

	bool LevelHandler::CanFreezeActor(Actors::ActorBase* actor, Actors::ActorBase* shooter)
	{
		return true;
	}

	bool LevelHandler::CanPlayersCollide() const
	{
		// Enable player-vs-player physical collision (bump apart + stand on each other) in local splitscreen co-op,
		// i.e. whenever more than one player shares the level. Online sessions override this to `false` and resolve
		// collisions server-side (see MpLevelHandler / PlayerOnServer).
		return (_players.size() > 1);
	}

	Recti LevelHandler::GetLevelBounds() const
	{
		return _levelBounds;
	}

	float LevelHandler::GetElapsedFrames() const
	{
		return _elapsedFrames;
	}

	float LevelHandler::GetGravity() const
	{
		constexpr float DefaultGravity = 0.3f;

		// Higher gravity in Reforged mode
		return (_isReforged ? DefaultGravity : DefaultGravity * 0.8f);
	}

	float LevelHandler::GetWaterLevel() const
	{
		return _waterLevel;
	}

	float LevelHandler::GetPlayerWaterLevel() const
	{
		// JJ2+ runs onPlayer() right before the player in each tick and the objects after it, so the player swims by the water
		// onPlayer() left, whatever the objects set it to later in the tick - here the frames between the ticks would take that
		// instead (bubbles set it every tick from both)
		return (_playerWaterLevelSet ? _playerWaterLevel : _waterLevel);
	}

	float LevelHandler::GetHurtInvulnerableTime() const
	{
		return 180.0f;
	}

	float LevelHandler::GetShieldDurationScale() const
	{
		return 1.0f;
	}

	bool LevelHandler::GetActiveBossHealth(std::int32_t& health, std::int32_t& maxHealth) const
	{
		health = 0;
		maxHealth = 0;

		if (_activeBoss == nullptr) {
#if defined(WITH_ANGELSCRIPT)
			// A boss a level script drives itself
			return (_scripts != nullptr && _scripts->GetScriptBossHealth(health, maxHealth));
#else
			return false;
#endif
		}

#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr && _scripts->HidesNativeBossMeter()) {
			return false;
		}
#endif

		health = _activeBoss->GetHealth();
		maxHealth = _activeBoss->GetMaxHealth();

		// Bosses with unlimited health have no meaningful bar to show
		return (maxHealth > 0 && maxHealth != INT32_MAX);
	}

	bool LevelHandler::IsBossActive() const
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr && _scripts->IsBossAreaActivated()) {
			return true;
		}
#endif
		return (_activeBoss != nullptr);
	}

	ArrayView<const std::shared_ptr<Actors::ActorBase>> LevelHandler::GetActors() const
	{
		return _actors;
	}

	ArrayView<Actors::Player* const> LevelHandler::GetPlayers() const
	{
		return _players;
	}

	Actors::ActorBase* LevelHandler::FindPlayerToStandOn(Actors::Player* player, float timeMult)
	{
		// No game-mode check here, unlike MpLevelHandler::IsPlayerStackingEnabled(): this handler only ever runs the
		// campaign, alone or in local splitscreen co-op, so every session it serves is already cooperative. Every
		// other mode - online and local splitscreen alike - goes through MpLevelHandler, which is where stacking is
		// restricted to Cooperation.
		//
		// Minimum horizontal overlap required to count as "on top of" the other player (not brushing its side)
		constexpr float MinHorizontalOverlap = 4.0f;
		// How close the feet must be to the other player's head to count as standing/landing on it
		constexpr float StandThreshold = 6.0f;

		// Only grab onto another player while falling or already resting, never while moving up (jumping off), a flying or
		// swimming one would stick to it
		Vector2f speed = player->GetSpeed();
		if (speed.Y < -0.1f || player->CanMoveVertically()) {
			return nullptr;
		}

		const AABBf& self = player->AABBInner;
		float feet = self.B;
		float nextFeet = feet + speed.Y * timeMult;

		// Treat the other player as a one-way platform: stand on it if our feet are at (or about to cross) its head
		// this frame, with enough horizontal overlap that we're really on top of it (not just brushing its side).
		for (auto* other : _players) {
			if (other == player || other->GetPlayerType() == PlayerType::Spectate || other->GetHealth() <= 0) {
				continue;
			}
			const AABBf& o = other->AABBInner;
			if (self.R - o.L < MinHorizontalOverlap || o.R - self.L < MinHorizontalOverlap) {
				continue;
			}
			float top = o.T;
			if (feet <= top + StandThreshold && nextFeet >= top - StandThreshold) {
				return other;
			}
		}
		return nullptr;
	}

	float LevelHandler::GetDefaultAmbientLight() const
	{
		return _defaultAmbientLight.W;
	}

	float LevelHandler::GetAmbientLight(Actors::Player* player) const
	{
		for (auto& viewport : _assignedViewports) {
			if (viewport->_targetActor == player) {
				return viewport->_ambientLightTarget;
			}
		}
		return 0.0f;
	}

	void LevelHandler::SetAmbientLight(Actors::Player* player, float value)
	{
		// Remember it on the player as well, so checkpoints can restore the light they were activated in even where
		// there is no viewport to read it back from (a dedicated server, or a server-side shadow of a remote player)
		if (player != nullptr) {
			player->SetCurrentAmbientLight(value);
		}

		for (auto& viewport : _assignedViewports) {
			if (viewport->_targetActor == player) {
				viewport->_ambientLightTarget = value;

				// Skip transition if it was changed at the beginning of level
				if (_elapsedFrames < FrameTimer::FramesPerSecond * 0.25f) {
					viewport->_ambientLight.W = value;
				}
			}
		}
	}

	void LevelHandler::InvokeAsync(Function<void()>&& callback)
	{
		_root->InvokeAsync(weak_from_this(), Death::move(callback));
	}

	LevelHandler::ViewportSetup LevelHandler::GetViewportSetup(std::int32_t width, std::int32_t height)
	{
		ViewportSetup setup;
		// The logical view, bounded by DefaultWidth/Height scaled by the rendering resolution preference
		setup.ViewSize = Rendering::UpscaleRenderPass::CalculateViewSize(width, height, DefaultWidth, DefaultHeight);
		setup.SceneSize = setup.ViewSize;
		setup.SceneBound = Vector2i(DefaultWidth, DefaultHeight);
		// A display wider than 16:9 is shown more of the level to the sides, or a box with bars at the sides
		setup.GameArea = Rendering::UpscaleRenderPass::CalculateGameArea(setup.SceneSize, GetLocalMaxViewAspect());
		// When zooming out in splitscreen, each player's camera shows a full-size view but their on-screen region is
		// only a fraction of the framebuffer, so the per-player image would be minified to roughly half resolution.
		// Supersampling the shared framebuffer restores the per-player resolution; the logical coordinate space (and
		// thus the HUD layout) stays unchanged.
		setup.Supersample = (PreferencesCache::PreferZoomOut && _assignedViewports.size() >= 3 ? 2 : 1);
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (ShouldUseDynamicSplitscreen()) {
			// The zoom changes there, so this is for its largest value
			setup.Supersample = (GetMaxDynamicZoom(setup.SceneBound) > 1.0f ? 2 : 1);
		}
#endif
		setup.NativeOutput = false;
		return setup;
	}

	bool LevelHandler::LoadLevel(LevelDescriptor& descriptor)
	{
		auto& resolver = ContentResolver::Get();
		LevelLoadOptions options = GetLevelLoadOptions();
		if (resolver.TryLoadLevel(_levelName, options, descriptor)) {
			return true;
		}

		// Try to search also "unknown" directory
		auto p = _levelName.partition('/');
		return (p[0] != "unknown"_s && resolver.TryLoadLevel(String("unknown/"_s + p[2]), options, descriptor));
	}

	LevelLoadOptions LevelHandler::GetLevelLoadOptions() const
	{
		LevelLoadOptions options;
		options.Difficulty = _difficulty;
		return options;
	}

	std::unique_ptr<SceneNode> LevelHandler::CreateRootNode()
	{
#if defined(WITH_EDITOR)
		if (_playTestDebug != nullptr) {
			// Updates the objects with the time of the play-test, see Editor::PlayTestDebug::SetOptions()
			return _playTestDebug->CreateRootNode();
		}
#endif
		return std::make_unique<SceneNode>();
	}

	void LevelHandler::AttachComponents(LevelDescriptor&& descriptor)
	{
		ZoneScopedC(0x4876AF);

		_levelDisplayName = Death::move(descriptor.DisplayName);

		LOGI("Level \"{}\" (from \"{}.j2l\") loaded", _levelDisplayName, _levelName);

		if (IsSandbox()) {
			// Nothing of it is shown
		} else if (!_levelDisplayName.empty()) {
			theApplication().GetGfxDevice().SetWindowTitle(String(NCINE_APP_NAME " - " + _levelDisplayName));
		} else {
			theApplication().GetGfxDevice().SetWindowTitle(NCINE_APP_NAME);
		}

		_defaultNextLevel = Death::move(descriptor.NextLevel);
		_defaultSecretLevel = Death::move(descriptor.SecretLevel);

		_tileMap = Death::move(descriptor.TileMap);
		_tileMap->SetOwner(this);
		_tileMap->SetParent(_rootNode.get());
		_waterRenderer = std::make_unique<Rendering::WaterRenderer>(this);
		_waterRenderer->SetParent(_rootNode.get());
		if (Effects::EffectSystem::IsSupported()) {
			_effects = std::make_unique<Effects::EffectSystem>(this);
			_effects->SetParent(_rootNode.get());
		}

		_eventMap = Death::move(descriptor.EventMap);
		_eventMap->SetLevelHandler(this);

		Vector2i levelBounds = _tileMap->GetLevelBounds();
		_levelBounds = Recti(0, 0, levelBounds.X, levelBounds.Y);
		_viewBoundsTarget = _levelBounds.As<float>();

		_defaultAmbientLight = descriptor.AmbientColor;

		_weatherType = descriptor.Weather;
		_weatherIntensity = descriptor.WeatherIntensity;
		_waterLevel = descriptor.WaterLevel;
		_waterLevelTarget = _waterLevel;

		_musicCurrentPath = Death::move(descriptor.MusicPath);
		_musicDefaultPath = _musicCurrentPath;

#if defined(WITH_AUDIO)
		if (!_musicCurrentPath.empty() && !IsSandbox()) {
			_music = ContentResolver::Get().GetMusic(_musicCurrentPath, _levelName);
			if (_music != nullptr) {
				_music->SetLooping(true);
				_music->SetGain(PreferencesCache::MasterVolume * PreferencesCache::MusicVolume);
				_music->SetSourceRelative(true);
				// Not started here: the rest of the level (the actors, their metadata on first sight) is
				// still to load, and the stream is fed from the main thread once per frame, so a stream
				// started now ran dry against that loading and came back with an audible gap after a second
				// of playing. OnBeginFrame() starts it once the first frames are through.
				_musicStartDelay = 2;
			}
		}
#endif

		_levelTexts = Death::move(descriptor.LevelTexts);
		_localizedLevelTexts = Death::move(descriptor.LocalizedTexts);
		_scriptTexts = Death::move(descriptor.ScriptTexts);
		_weapons = Death::move(descriptor.Weapons);
		for (const WeaponImage& image : _weapons.Images) {
			if (Metadata* metadata = ContentResolver::Get().AcquireWeaponImage(image)) {
				_weaponAssets.Images.push_back(metadata->Path);
			}
		}
		for (const WeaponSound& sound : _weapons.Sounds) {
			_weaponAssets.Sounds.push_back(ContentResolver::Get().AcquireWeaponSound(sound));
		}
#if defined(WITH_ANGELSCRIPT)
		_tileDiffuseOverrides = Death::move(descriptor.TileDiffuseOverrides);
		_spriteRecolors = Death::move(descriptor.SpriteRecolors);
#endif
		ApplyLevelSettings(descriptor.Settings);

		LoadLevelScripts(descriptor.FullPath);

#if defined(WITH_ANGELSCRIPT)
		if (_scripts == nullptr) {
			// Only a script reads them, the tile map has them already
			_tileDiffuseOverrides = {};
			_spriteRecolors = {};
		}
#endif

#if defined(DEATH_TARGET_DREAMCAST)
		// The heap window is the binding constraint of this console and a level is the largest thing that
		// is ever loaded into it, so what one costs is worth a line in the log every time
		nCine::Backends::DcPlatform::LogMemoryStatus("level loaded");
#endif
	}

	void LevelHandler::LoadLevelScripts(StringView fullPath)
	{
		LoadLevelScripts(fullPath, {});
	}

	void LevelHandler::LoadLevelScripts(StringView fullPath, StringView scriptText)
	{
#if defined(WITH_ANGELSCRIPT) || defined(DEATH_TRACE)
		// TODO: Allow script signing
		if (PreferencesCache::AllowUnsignedScripts) {
			String scriptPathCaseInsensitive;
			if (!fullPath.empty()) {
				const StringView foundDot = fullPath.findLast('.');
				String scriptPath = fullPath.prefix(foundDot ? foundDot.begin() : fullPath.end()) + ".j2as"_s;
				scriptPathCaseInsensitive = fs::FindPathCaseInsensitive(scriptPath);
				if (scriptPathCaseInsensitive.empty() && !scriptText.empty()) {
					scriptPathCaseInsensitive = scriptPath;
				} else if (scriptText.empty() && !fs::IsReadableFile(scriptPathCaseInsensitive)) {
					scriptPathCaseInsensitive = {};
				}
			}
#	if defined(WITH_ANGELSCRIPT)
			SmallVector<Scripting::ScriptMutator, 0> mutators;
			CollectMutators(mutators);
			if (!scriptPathCaseInsensitive.empty() || !mutators.empty()) {
				_scripts = std::make_unique<Scripting::LevelScriptLoader>(this, scriptPathCaseInsensitive, scriptText, mutators);
			}
#	else
			if (!scriptPathCaseInsensitive.empty()) {
				LOGW("Level requires scripting, but scripting support is disabled in this build");
			}
#	endif
		}
#endif
	}

	void LevelHandler::CollectMutators(SmallVectorImpl<Scripting::ScriptMutator>& mutators)
	{
		// Only servers have them
	}

	std::unique_ptr<UI::HUD> LevelHandler::CreateHUD()
	{
		return std::make_unique<UI::HUD>(this);
	}

	Vector2f LevelHandler::FindClearSpawnPosition(Vector2f spawnPosition, Vector2f offset)
	{
		if (_tileMap == nullptr || (offset.X == 0.0f && offset.Y == 0.0f)) {
			return spawnPosition;
		}

		// Headroom demanded above the hitbox, so a spot that only just fits is not taken. The **top** is the
		// side that needs it and the only side that can have it. It needs it because the position is truncated
		// to whole pixels when the player is created, which moves them up by up to one, and because the offset
		// is a *lift* - both spend their margin at the top. No other side can take one: the player is meant to
		// be standing on solid floor, so a margin below would reject every ground-level spawn there is.
		//
		// 4 px was tried first and changes nothing on the level this was reported from: `rescue/colon2`
		// starts in a space barely taller than the player, and the half-strength offset there clears 4 but
		// not 8.
		constexpr float SpawnHeadroom = 8.0f;
		static const float OffsetScales[] = { 1.0f, 0.5f, 0.0f };

		for (float scale : OffsetScales) {
			Vector2f candidate = Vector2f(spawnPosition.X + offset.X * scale, spawnPosition.Y + offset.Y * scale);
			// The player's own hitbox, taken from Player::OnUpdateHitbox() - the Reforged one, which is the
			// wider and taller of the two, so a spot accepted here fits in either mode
			AABBf aabb = AABBf(candidate.X - 11.0f, candidate.Y + 8.0f - 18.0f - SpawnHeadroom,
				candidate.X + 11.0f, candidate.Y + 8.0f + 12.0f);
			TileCollisionParams params = { TileDestructType::None, true };
			if (_tileMap->IsTileEmpty(aabb, params)) {
				return candidate;
			}
		}

		// The spawn point itself, which is where the level says to start and so is the one place that cannot
		// be argued with. Players then begin stacked and push each other apart, which is harmless.
		return spawnPosition;
	}

	void LevelHandler::SpawnPlayers(const LevelInitialization& levelInit)
	{
		std::int32_t playerCount = levelInit.GetPlayerCount();

		for (std::int32_t i = 0; i < std::int32_t(arraySize(levelInit.PlayerCarryOvers)); i++) {
			if (levelInit.PlayerCarryOvers[i].Type == PlayerType::None) {
				continue;
			}

			Vector2 spawnPosition = _eventMap->GetSpawnPosition(levelInit.PlayerCarryOvers[i].Type);
			if (spawnPosition.X < 0.0f && spawnPosition.Y < 0.0f) {
				spawnPosition = _eventMap->GetSpawnPosition(PlayerType::Jazz);
				if (spawnPosition.X < 0.0f && spawnPosition.Y < 0.0f) {
					// Nothing is drawn without a player, so a level that ends up here shows only a black
					// screen - worth a line in the log, because nothing else will say why
					LOGW("Level has no start position for player {}, the player cannot be spawned", i);
					continue;
				}
			}

			// The offset exists only so co-op players do not start standing inside one another. It is checked
			// against the tileset rather than applied blind - see FindClearSpawnPosition(), which the local
			// splitscreen path in MpLevelHandler shares, because that one had the same defect and its own
			// copy of the arithmetic.
			float offsetX = (float)((i * 10) - ((playerCount - 1) * 5));
			float offsetY = (float)(-(i * 20) + ((playerCount - 1) * 5));
			Vector2f playerPos = FindClearSpawnPosition(Vector2f(spawnPosition.X, spawnPosition.Y), Vector2f(offsetX, offsetY));

			std::shared_ptr<Actors::Player> player = std::make_shared<Actors::Player>();
			std::uint8_t playerParams[2] = { (std::uint8_t)levelInit.PlayerCarryOvers[i].Type, (std::uint8_t)i };
			player->OnActivated(Actors::ActorActivationDetails(
				this,
				Vector3i((std::int32_t)playerPos.X, (std::int32_t)playerPos.Y, PlayerZ - i),
				playerParams
			));

			Actors::Player* ptr = player.get();
			_players.push_back(ptr);
			AddActor(player);
			AssignViewport(ptr);

			ptr->ReceiveLevelCarryOver(levelInit.LastExitType, levelInit.PlayerCarryOvers[i]);
		}

		_hud = CreateHUD();
		_hud->BeginFadeIn((levelInit.LastExitType & ExitType::FastTransition) == ExitType::FastTransition);
	}

	std::shared_ptr<Actors::Player> LevelHandler::CreateResumablePlayer(std::int32_t index)
	{
		return std::make_shared<Actors::Player>();
	}

	bool LevelHandler::IsCheatingAllowed(Actors::Player* player)
	{
		return PreferencesCache::AllowCheats;
	}

	Vector2i LevelHandler::GetViewSize() const
	{
		return _viewSize;
	}

	Vector2i LevelHandler::GetSceneViewSize() const
	{
		return _sceneSize;
	}

	Vector2i LevelHandler::GetSceneViewBound() const
	{
		return _sceneBound;
	}

	Recti LevelHandler::GetGameArea() const
	{
		return _gameArea;
	}

	Rectf LevelHandler::GetHudGameArea() const
	{
		return _hudGameArea;
	}

	Vector2i LevelHandler::GetMaxWorldViewSize() const
	{
		return _maxWorldViewSize;
	}

	Vector2i LevelHandler::CalculateMaxWorldViewSize() const
	{
		// A viewport zoomed out while its view eases to its own size shows more than the part the viewports are laid out in
		Vector2f size = (_gameArea.W > 0 ? Vector2f((float)_gameArea.W, (float)_gameArea.H) : Vector2f((float)DefaultWidth, (float)DefaultHeight));
		for (auto& viewport : _assignedViewports) {
			Vector2f worldSize = viewport->GetGameViewSize();
			size.X = std::max(size.X, worldSize.X);
			size.Y = std::max(size.Y, worldSize.Y);
		}
		return Vector2i((std::int32_t)ceilf(size.X), (std::int32_t)ceilf(size.Y));
	}

	void LevelHandler::SetMaxViewSize(Vector2i size)
	{
		if (_maxViewSize == size) {
			return;
		}
		_maxViewSize = size;
		// A script asks while the level is loaded too, before there's anything to lay out
		if (!_assignedViewports.empty() && _sceneSize.Y > 0) {
			CommitViewports();
		}
	}

	Vector2i LevelHandler::GetMaxViewSize() const
	{
		return _maxViewSize;
	}

	float LevelHandler::GetMaxViewAspect() const
	{
		if (_maxViewSize.X <= 0 || _maxViewSize.Y <= 0) {
			return Rendering::UpscaleRenderPass::MaxWideAspect;
		}
		return std::max((float)_maxViewSize.X / (float)DefaultHeight, Rendering::UpscaleRenderPass::StandardAspect);
	}

	float LevelHandler::GetLocalMaxViewAspect() const
	{
		return std::min(PreferencesCache::ExtendUltrawideView ? Rendering::UpscaleRenderPass::MaxWideAspect
			: Rendering::UpscaleRenderPass::MaxFillAspect, GetMaxViewAspect());
	}

	bool LevelHandler::CanReleaseViewTransition() const
	{
		return (_hud == nullptr || !_hud->IsFadingIn()) && _pauseMenu == nullptr;
	}

	void LevelHandler::UpdateViewTransition()
	{
		// Whatever depends on the size of the view follows the part of the level shown as it eases, instead of jumping
		if (_viewTransitionFromHeight > 0 && !_assignedViewports.empty() && CanReleaseViewTransition()) {
			_viewTransitionFromHeight = 0;
			for (auto& viewport : _assignedViewports) {
				viewport->ReleaseViewTransition();
			}
		}
	}

	void LevelHandler::OnBeginFrame()
	{
		ZoneScopedC(0x4876AF);

		// Once per frame, the activation of the events and every script object asks for it
		_maxWorldViewSize = CalculateMaxWorldViewSize();

		float timeMult = theApplication().GetTimeMult();
#if defined(WITH_EDITOR)
		if DEATH_UNLIKELY(_playTestDebug != nullptr) {
			// The time of the level runs slower, or stands still, while the play-test asks for it
			timeMult = _playTestDebug->BeginFrame(timeMult);
		}
#endif

#if defined(DEATH_DEBUG)
		if DEATH_UNLIKELY(!_debugStartupCommands.empty()) {
			auto commands = Death::move(_debugStartupCommands);
			_debugStartupCommands = {};
			for (const String& command : commands) {
				OnConsoleCommand(command);
			}
		}
#endif

#if defined(WITH_AUDIO)
		// The level music is started only after the first frames have loaded what they load (see the level
		// loading above); it keeps playing under the pause menu, so a pause in the meantime changes nothing
		if DEATH_UNLIKELY(_musicStartDelay > 0 && --_musicStartDelay == 0 && _music != nullptr) {
			_music->Play();
		} else if DEATH_UNLIKELY(_musicStartDelay == 0 && _music != nullptr && _music->IsStopped()) {
			// A looping stream that reports itself stopped was stopped by something other than the game:
			// the only in-game paths either replace it or clear the pointer, and a pause does not stop it.
			// The audio device releases every player when it decides the output has gone away (see
			// AudioDeviceBase::CheckForStalledSources() and ALAudioDevice::CheckDeviceConnection()), which
			// frees the sources for new sounds but leaves anything long-lived stopped for good - nothing
			// else in the game ever starts the music a second time. Rescheduling the start handles that,
			// and costs one retry a second rather than one a frame if the device is genuinely gone.
			_musicStartDelay = MusicRestartDelay;
		}
#endif

		if DEATH_LIKELY(_pauseMenu == nullptr) {
			UpdatePressedActions();

			bool isGamepad;
			// Every player here can open the menu, by its own gamepad too
			bool menuHit = false;
			std::int32_t inputCount = std::clamp<std::int32_t>((std::int32_t)_players.size(), 1, ControlScheme::MaxSupportedPlayers);
			for (std::int32_t i = 0; i < inputCount; i++) {
				menuHit |= ((_playerInputs[i].PressedActions & ~_playerInputs[i].PressedActionsLast & (1ull << (std::int32_t)PlayerAction::Menu)) != 0);
			}
			if DEATH_UNLIKELY(menuHit) {
				if (_console->IsVisible()) {
					HideConsole();
				} else if (_nextLevelType == ExitType::None) {
					PauseGame();
				}
			} else if DEATH_UNLIKELY(PlayerActionHit(nullptr, PlayerAction::Console, true, isGamepad)) {
				if (_console->IsVisible()) {
					if (isGamepad) {
						HideConsole();
					}
				} else {
					ShowConsole();
				}
			}

			// The open console suppresses every gameplay action (see PlayerActionHit()), so its on-screen keyboard
			// toggle has to read the raw input state instead. It's the same button the menu uses for its text fields,
			// so a player without a hardware keyboard can type commands and chat messages here as well. Only the gamepad
			// bit is tested, because the key bound to the same action is also typed into the input line.
			if DEATH_UNLIKELY(_console->IsVisible() && theApplication().CanShowScreenKeyboard()) {
				constexpr std::uint64_t ChangeWeaponGamepadBit = (1ull << (32 + (std::int32_t)PlayerAction::ChangeWeapon));
				const auto& rawInput = _playerInputs[0];
				if ((rawInput.PressedActions & ChangeWeaponGamepadBit) != 0 && (rawInput.PressedActionsLast & ChangeWeaponGamepadBit) == 0) {
					_console->ToggleScreenKeyboard();
				}
			}
#if defined(DEATH_DEBUG)
			if DEATH_UNLIKELY(IsCheatingAllowed(nullptr) && PlayerActionPressed(nullptr, PlayerAction::ChangeWeapon) && PlayerActionHit(0, PlayerAction::Jump)) {
				_cheatsUsed = true;
				BeginLevelChange(nullptr, ExitType::Warp | ExitType::FastTransition);
			}
#endif
		}

#if defined(WITH_AUDIO)
		// Destroy stopped players and resume music after Sugar Rush
		if (_sugarRushMusic != nullptr && _sugarRushMusic->IsStopped()) {
			_sugarRushMusic = nullptr;
			if (_music != nullptr) {
				_music->Play();
			}
		}

		auto it = _playingSounds.begin();
		while (it != _playingSounds.end()) {
			if ((*it)->IsStopped()) {
				it = _playingSounds.eraseUnordered(it);
				continue;
			}
			++it;
		}

		for (std::size_t i = 0; i < _sfxEchoes.size(); ) {
			SfxEcho& echo = _sfxEchoes[i];
			echo.FramesLeft -= timeMult;
			if (echo.FramesLeft > 0.0f) {
				i++;
				continue;
			}
			PlaySfxOnce(echo.Buffer, Vector3f(echo.Pos.X, echo.Pos.Y, 0.0f), echo.SourceRelative, echo.Gain, echo.Pitch, false);
			_sfxEchoes.erase(_sfxEchoes.begin() + i);
		}
#endif

		bool levelTimeRuns = (!IsPausable() || _pauseMenu == nullptr);
#if defined(WITH_EDITOR)
		// Nothing of the level goes on in a frame its time stands still in, see Editor::PlayTestDebug::Step()
		levelTimeRuns = (levelTimeRuns && (_playTestDebug == nullptr || !_playTestDebug->IsFrameFrozen()));
#endif
		if DEATH_LIKELY(levelTimeRuns) {
			if (_nextLevelType != ExitType::None) {
				_nextLevelTime -= timeMult;
				ProcessQueuedNextLevel();
			}

			ProcessEvents(timeMult);
			ProcessWeather(timeMult);

			// A level script moves the water in its ticks instead, so what it sets every tick doesn't bob between them
#if defined(WITH_ANGELSCRIPT)
			if (_scripts == nullptr)
#endif
			{
				UpdateWaterLevel(timeMult * (70.0f / 60.0f));
			}

#if defined(WITH_PHYSICS_PROBE)
			// Before the actors update, so the input it puts in takes effect this tick and the state it logs
			// is what the previous tick left behind
			if (PreferencesCache::PhysicsProbe) {
				if (_physicsProbe == nullptr) {
					_physicsProbe = std::make_unique<Tests::PhysicsProbe>(this);
				}
				_physicsProbe->OnUpdate(timeMult);
			}
#endif

			// The level goes on for a while after its boss is defeated, one that dies over a while ends it itself (or its level script does)
			if (_activeBoss != nullptr && _activeBoss->IsDefeated() && !_activeBoss->CountsDownDeath() && _activeBoss->UpdateDefeat(timeMult)) {
				_activeBoss = nullptr;
				_endsAfterBoss = true;
			}
			if (_endsAfterBoss) {
				_endsAfterBoss = false;
				BeginLevelChange(nullptr, ExitType::Boss);
			}

#if defined(WITH_ANGELSCRIPT)
			if (_scripts != nullptr) {
				_scripts->OnLevelUpdate(timeMult);
			}
#endif
		}
	}

	void LevelHandler::OnReplacing()
	{
#if defined(WITH_ANGELSCRIPT)
		// The sprites a script redrew are the ones every level draws, the next level gets them as they were
		if (_scripts != nullptr) {
			_scripts->OnReplacing();
		}
#endif
	}

	void LevelHandler::OnEndFrame()
	{
		ZoneScopedC(0x4876AF);

		float timeMult = theApplication().GetTimeMult();
#if defined(WITH_EDITOR)
		if DEATH_UNLIKELY(_playTestDebug != nullptr) {
			// The same as at the beginning of the frame, see Editor::PlayTestDebug::BeginFrame()
			timeMult = _playTestDebug->GetFrameTimeMult(timeMult);
		}
#endif
		auto& resolver = ContentResolver::Get();

		if DEATH_UNLIKELY(_checkpointSnapshotPending) {
			CreateCheckpointSnapshot();
		}

		_tileMap->OnEndFrame();
		if (_effects != nullptr) {
			_effects->OnEndFrame();
		}

		if DEATH_LIKELY(!IsPausable() || _pauseMenu == nullptr) {
			// Every actor applies its position to its renderer when it updates itself, but an actor can still be
			// moved afterwards by another actor that updates later - a platform carrying it, most visibly - and
			// would then be drawn a whole frame behind. This runs after all the updates and before the scene is
			// visited, so the drawn position is always the final one. ResolveCollisions() does it in its own pass over
			// the actors, before it clears `IsDirty`, which is what decides whether the position keeps its sub-pixel part.
			const bool updateRenderers = !resolver.IsHeadless();
#if defined(WITH_EDITOR)
			// Nothing touches anything in a frame the time of the play-test stands still in, but what is moved by hand
			// (see Editor::PlayTestDebug::TeleportPlayer()) is still shown where it is now and the camera still follows it
			if DEATH_LIKELY(_playTestDebug == nullptr || !_playTestDebug->IsFrameFrozen()) {
				ResolveCollisions(timeMult, updateRenderers);
			} else if (updateRenderers) {
				for (auto& actor : _actors) {
					actor->UpdateRendererPosition();
				}
			}
#else
			ResolveCollisions(timeMult, updateRenderers);
#endif

			if (!resolver.IsHeadless()) {
#if defined(NCINE_HAS_GAMEPAD_RUMBLE)
				_rumble.OnEndFrame(timeMult);
#endif

				UpdateViewTransition();
				for (auto& viewport : _assignedViewports) {
					viewport->UpdateCamera(timeMult);
				}
#if defined(WITH_DYNAMIC_SPLITSCREEN)
				if (_dynamicSplitscreen != nullptr && _dynamicSplitscreen->Update(timeMult)) {
					// Only other views are rendered from now on, nothing else changes
					Viewport::GetChain().clear();
					RegisterViewports();
				}
#endif

#if defined(WITH_AUDIO)
				if (!_assignedViewports.empty()) {
					// Update audio listener position
					IAudioDevice& audioDevice = theServiceLocator().GetAudioDevice();
					if (_assignedViewports.size() == 1) {
						// A free camera has no target, so nothing it hears moves relative to it
						Actors::ActorBase* listener = _assignedViewports[0]->_targetActor;
						audioDevice.UpdateListener(Vector3f(_assignedViewports[0]->_cameraPos, 0.0f),
							Vector3f(listener != nullptr ? listener->GetSpeed() : Vector2f::Zero, 0.0f));
					} else {
						audioDevice.UpdateListener(Vector3f::Zero, Vector3f::Zero);

						// All audio players must be updated to the nearest listener
						for (auto& current : _playingSounds) {
							if (auto* currentForSplitscreen = runtime_cast<AudioBufferPlayerForSplitscreen>(current.get())) {
								currentForSplitscreen->UpdatePosition();
							}
						}
					}
				}
#endif
			}

			_elapsedFrames += timeMult;
		}

		if (!resolver.IsHeadless()) {
			for (auto& viewport : _assignedViewports) {
				viewport->OnEndFrame();
			}

#if defined(DEATH_DEBUG) && defined(WITH_IMGUI)
			if DEATH_UNLIKELY(PreferencesCache::PerformanceMetrics == PerformanceMetricsLevel::Detailed && !_assignedViewports.empty()) {
				ImDrawList* drawList = ImGui::GetBackgroundDrawList();
				const auto& mainViewport = *_assignedViewports[0];

				std::size_t actorsCount = _actors.size();
				for (std::size_t i = 0; i < actorsCount; i++) {
					auto* actor = _actors[i].get();

					auto pos = WorldPosToScreenSpace(actor->_pos, mainViewport);
					auto aabbMin = WorldPosToScreenSpace({ actor->AABB.L, actor->AABB.T }, mainViewport);
					auto aabbMax = WorldPosToScreenSpace({ actor->AABB.R, actor->AABB.B }, mainViewport);
					auto aabbInnerMin = WorldPosToScreenSpace({ actor->AABBInner.L, actor->AABBInner.T }, mainViewport);
					auto aabbInnerMax = WorldPosToScreenSpace({ actor->AABBInner.R, actor->AABBInner.B }, mainViewport);

					drawList->AddRect(ImVec2(pos.x - 2.4f, pos.y - 2.4f), ImVec2(pos.x + 2.4f, pos.y + 2.4f), ImColor(0, 0, 0, 220));
					drawList->AddRect(ImVec2(pos.x - 1.0f, pos.y - 1.0f), ImVec2(pos.x + 1.0f, pos.y + 1.0f), ImColor(120, 255, 200, 220));
					drawList->AddRect(aabbMin, aabbMax, ImColor(120, 200, 255, 180));
					drawList->AddRect(aabbInnerMin, aabbInnerMax, ImColor(255, 255, 255));
				}
			}
#endif
		}

		TracyPlot("Actors", static_cast<std::int64_t>(_actors.size()));
	}

	void LevelHandler::OnInitializeViewport(std::int32_t width, std::int32_t height)
	{
		ZoneScopedC(0x4876AF);

		auto& resolver = ContentResolver::Get();
		if (resolver.IsHeadless()) {
			// Use only the main viewport in headless mode
			_rootNode->SetParent(&theApplication().GetRootNode());
			return;
		}

		ViewportSetup setup = GetViewportSetup(width, height);
		Vector2i prevSceneSize = _sceneSize;
		Vector2i prevSceneBound = _sceneBound;
		_viewSize = setup.ViewSize;
		_sceneSize = setup.SceneSize;
		_sceneBound = setup.SceneBound;
		_gameArea = setup.GameArea;
		if (_gameArea.W > 0 && _gameArea.H > 0) {
			// Of the shape of the part of the scene but from the view of the HUD, so it's the same whether the scene is larger
			Recti hudArea = Rendering::UpscaleRenderPass::CalculateGameArea(_viewSize, (float)_gameArea.W / (float)_gameArea.H);
			_hudGameArea = Rectf((float)hudArea.X, (float)hudArea.Y, (float)hudArea.W, (float)hudArea.H);
		} else {
			_hudGameArea = Rectf(0.0f, 0.0f, (float)_viewSize.X, (float)_viewSize.Y);
		}
		std::int32_t w = _viewSize.X;
		std::int32_t h = _viewSize.Y;

		bool useHalfRes = (setup.Supersample > 1);
		const bool sceneIsLarger = (_sceneSize != _viewSize);
		// A whole-picture rescale shader shows the HUD together with the scene, see UpscaleRenderPass::SetOverlayInput()
		const bool hudReadByScene = (sceneIsLarger && !setup.NativeOutput && Rendering::UpscaleRenderPass::RescalesWholePicture());
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		// Pixels of the zoomed out views are smaller than those of the interface, but the shader has to see them as they are
		_rescalesViews = (setup.Supersample > 1 && !setup.NativeOutput && Rendering::UpscaleRenderPass::GetEdgeRescaleShader() != nullptr);
#endif
		// The interface is then rescaled on its own too, where the shader has a variant for it
		const bool hudIsSeparate = (sceneIsLarger || (_rescalesViews && Rendering::UpscaleRenderPass::HasExtendedView));
		if (hudIsSeparate) {
			// Straight to the screen, the scene isn't an integer multiple of the interface
			_hudUpscalePass.Initialize(w, h, width, height, 1, true, setup.NativeOutput || hudReadByScene);
			if (hudReadByScene) {
				_hudUpscalePass.Detach();
			}
		}
		_upscalePass.SetOverlayInput(hudReadByScene ? _hudUpscalePass.GetTargetTexture() : nullptr);
		_upscalePass.SetInputRescaled(_rescalesViews);
		_upscalePass.Initialize(_sceneSize.X, _sceneSize.Y, width, height, _rescalesViews ? 1 : setup.Supersample, false, setup.NativeOutput);
		// Bars at the sides or an empty quarter of splitscreen aren't covered by any viewport
		_upscalePass.SetClearEveryFrame(_assignedViewports.size() != 1 || _gameArea != Recti(0, 0, _sceneSize.X, _sceneSize.Y));

		// When the scene is supersampled, the HUD and in-game menu are rendered through a separate overlay pass at the
		// native resolution and then composited (nearest, so clean integer scaling) into the supersampled scene buffer,
		// on top of the player viewports. The combined buffer is then upscaled to the window by the scene pass, with the
		// whole-picture rescale shaders applied to everything at the end. The others were already applied to every view
		// (see _rescalesViews), and the overlay is then drawn straight to the screen. When not supersampling, the HUD stays in
		// the scene pass directly as before. The pass can refuse to supersample (the direct tier renders straight into
		// the screen framebuffer, and it is forced off on Vita), and there the overlay would render its UI before the
		// scene instead of compositing on top of it, so it follows the factor the pass actually applied.
		_hudOverlayActive = (_upscalePass.GetSupersample() > 1 || hudIsSeparate || _rescalesViews);
		if (_hudOverlayActive) {
			if (!hudIsSeparate) {
				// The overlay renders at the logical size; its composite quad is also logical, so it fills the logical view
				// and is rasterized into the (supersampled) scene buffer at an integer scale
				_hudUpscalePass.Initialize(w, h, w, h, 1, true);
				// Composite the overlay into the scene buffer (on top of the player viewports) instead of to the screen
				_hudUpscalePass.SetParent(_upscalePass.GetNode());
			}
		} else {
			// Also its antialiasing, which would go on showing the last image of the HUD
			_hudUpscalePass.Detach();
		}

		// The view eases from the size shown before, or when it's allowed to be of another size, a resized window doesn't
		float liveTransitionScale = 0.0f;
		if (prevSceneSize.Y <= 0) {
			// Only from a view allowed to be of another size and of a similar scale, a level editor's is of the size of the window
			IRootController::SceneViewInfo lastView = _root->GetLastSceneView();
			Vector2i lastBound = (lastView.Bound.Y > 0 ? lastView.Bound : Vector2i(DefaultWidth, DefaultHeight));
			std::int32_t lastHeight = lastView.Height;
			_viewTransitionFromHeight = (lastBound != _sceneBound && lastHeight * 2 >= _sceneSize.Y && lastHeight <= _sceneSize.Y * 2 ? lastHeight : 0);
		} else if (prevSceneBound != _sceneBound && std::abs(prevSceneSize.Y - _sceneSize.Y) > 1) {
			liveTransitionScale = (float)_sceneSize.Y / (float)prevSceneSize.Y;
		}

#if defined(RHI_CAP_SHADERS) && defined(RHI_CAP_FRAMEBUFFERS)
		// The bloom + lighting post-processing shaders are only used by the shader render path; the software
		// backend skips the whole chain and renders the scene directly to the screen (see RhiFwd.h)
		bool notInitialized = (_combineShader == nullptr);
		if (notInitialized) {
			LOGI("Acquiring required shaders");

			// Every light of a viewport goes out as one mesh, so there is no per-light program to acquire
			_lightingMeshShader = resolver.GetShader(PrecompiledShader::LightingMesh);
			if (_lightingMeshShader == nullptr) { LOGW("PrecompiledShader::LightingMesh failed"); }
			_blurShader = resolver.GetShader(PrecompiledShader::Blur);
			if (_blurShader == nullptr) { LOGW("PrecompiledShader::Blur failed"); }
			_downsampleShader = resolver.GetShader(PrecompiledShader::Downsample);
			if (_downsampleShader == nullptr) { LOGW("PrecompiledShader::Downsample failed"); }
			_combineShader = resolver.GetShader(PrecompiledShader::Combine);
			if (_combineShader == nullptr) { LOGW("PrecompiledShader::Combine failed"); }
		}
#	if !defined(RHI_LOW_POWER_GPU)
		// The whole scene dithered, the HUD is drawn after it (see PreferencesCache::Dithering), picked again
		// whenever the preferences change
		Shader* combineDither = resolver.GetShader(PrecompiledShader::CombineDither);
		_combineShader = (IsScreenDithered() && combineDither != nullptr ? combineDither : resolver.GetShader(PrecompiledShader::Combine));
#	endif
#endif
#if !defined(RHI_CAP_SHADERS) || !defined(RHI_CAP_FRAMEBUFFERS)
		// Software renderer: the bloom + shader-lighting chain is capability-gated out, but the viewport compositor
		// still needs the Combine program so the software device recognizes the draw (object label "Combine" ->
		// SwEffect::Combine) and runs the CPU dynamic-lighting combine in its place instead of a fragment.
		if (_combineShader == nullptr) {
			_combineShader = resolver.GetShader(PrecompiledShader::Combine);
			if (_combineShader == nullptr) { LOGW("PrecompiledShader::Combine failed"); }
		}
#endif

		// Attach the HUD and console to the active overlay/scene node (re-evaluated every time, as the overlay can be
		// toggled on or off when the player count changes)
		SceneNode* hudParent = GetHudParentNode();
		if (_hud != nullptr) {
			_hud->SetParent(hudParent);
		}
		if (_console != nullptr) {
			_console->SetParent(hudParent);
		}
#if defined(WITH_EDITOR)
		if (_playTestDebug != nullptr) {
			_playTestDebug->UpdateOverlay();
		}
#endif

		// Acquired on every tier: the console fixed-function backends need this program bound for the water
		// description in its fixed_function block to run at all, exactly as the shader path needs it for the
		// fragment stage. Both quality variants carry the same console block, so the preference still picks
		// the program - there is simply nothing left for it to reduce there.
		_combineWithWaterShader = resolver.GetShader(PreferencesCache::LowWaterQuality
			? (IsScreenDithered() ? PrecompiledShader::CombineWithWaterLowDither : PrecompiledShader::CombineWithWaterLow)
			: (IsScreenDithered() ? PrecompiledShader::CombineWithWaterDither : PrecompiledShader::CombineWithWater));
		if (_combineWithWaterShader == nullptr) {
			if (PreferencesCache::LowWaterQuality) {
				LOGW("PrecompiledShader::CombineWithWaterLow failed");
			} else {
				LOGW("PrecompiledShader::CombineWithWater failed");
			}
		}
		// The water in front of a layer behind the others, on every tier as well - the console blocks of this program draw it
		_waterShader = resolver.GetShader(PreferencesCache::LowWaterQuality ? PrecompiledShader::WaterLow : PrecompiledShader::Water);

#if defined(WITH_DYNAMIC_SPLITSCREEN)
		const bool useDynamicSplitscreen = ShouldUseDynamicSplitscreen();
		if (!useDynamicSplitscreen) {
			_dynamicSplitscreen = nullptr;
		} else if (_dynamicSplitscreen == nullptr) {
			_dynamicSplitscreen = std::make_unique<Rendering::DynamicSplitscreen>(this);
		}
#endif

		// The viewports in the coordinates of the HUD, by their place in the part of the scene the world is shown in
		const Rectf& hudArea = _hudGameArea;
		const float hudScaleX = hudArea.W / (float)std::max<std::int32_t>(_gameArea.W, 1);
		const float hudScaleY = hudArea.H / (float)std::max<std::int32_t>(_gameArea.H, 1);
		for (std::size_t i = 0; i < _assignedViewports.size(); i++) {
			Rendering::PlayerViewport& viewport = *_assignedViewports[i];
			Recti bounds = GetPlayerViewportBounds(_gameArea, (std::int32_t)i);
			Vector2i renderedSize = (useHalfRes ? bounds.GetSize() * 2 : bounds.GetSize());
			bool isInCell = false;
#if defined(WITH_DYNAMIC_SPLITSCREEN)
			if (useDynamicSplitscreen) {
				bounds = _gameArea;
				renderedSize = Rendering::DynamicSplitscreen::GetRenderedViewSize(bounds.GetSize(), GetMaxDynamicZoom(_sceneBound));
				isInCell = true;
			}
#endif
			bool firstInitialized = viewport.Initialize(_rootNode.get(), _upscalePass.GetNode(), bounds, renderedSize, isInCell);

			float hudLeft = hudArea.X + roundf((bounds.X - _gameArea.X) * hudScaleX);
			float hudTop = hudArea.Y + roundf((bounds.Y - _gameArea.Y) * hudScaleY);
			viewport._hudBounds = Rectf(hudLeft, hudTop, hudArea.X + roundf((bounds.X + bounds.W - _gameArea.X) * hudScaleX) - hudLeft,
				hudArea.Y + roundf((bounds.Y + bounds.H - _gameArea.Y) * hudScaleY) - hudTop);

			if (firstInitialized) {
				if (_viewTransitionFromHeight > 0 && !isInCell) {
					viewport.StartViewTransition((float)_sceneSize.Y / (float)_viewTransitionFromHeight, true);
				}
				InitializeCamera(viewport);
			} else if (liveTransitionScale > 0.0f && !isInCell) {
				viewport.StartViewTransition(liveTransitionScale, _viewTransitionFromHeight > 0);
				// The camera was placed for the previous size
				viewport.UpdateCamera(0.0f);
			}
		}

		// A limited view is at least as wide as the viewports, which are known only now (a restored level is limited before)
		if (!_players.empty() && _tileMap != nullptr && (_levelBounds.X != 0 || _levelBounds.W != _tileMap->GetLevelBounds().X)) {
			// Only the views of this machine, the limit itself stays as it is
			LevelHandler::LimitCameraView(_players[0], _players[0]->GetPos(), _levelBounds.X, _levelBounds.W);
		}

		bool updateCameras = (_pauseMenu != nullptr);	// Force update camera if game is paused
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		updateCameras |= (_dynamicSplitscreen != nullptr);
#endif
		if (updateCameras) {
			for (auto& viewport : _assignedViewports) {
				viewport->UpdateCamera(0.0f);
			}
		}

#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (_dynamicSplitscreen != nullptr) {
			_dynamicSplitscreen->Initialize(_upscalePass.GetNode());
		}
		if (_tileMap != nullptr && _assignedViewports.size() > 1) {
			// The rendered views are larger there because of the zoom, but the layers have to stay where they are without it
			Tiles::TileMapViewOptions options = _tileMap->GetViewOptions();
			options.Placement = (_dynamicSplitscreen != nullptr ? Tiles::LayerPlacement::ReferenceView : Tiles::LayerPlacement::Gameplay);
			options.ReferenceViewSize = _gameArea.GetSize();
			_tileMap->SetViewOptions(options);
		}
#endif

		RegisterViewports();

		if DEATH_UNLIKELY(_pauseMenu != nullptr) {
			_pauseMenu->OnInitializeViewport(_viewSize.X, _viewSize.Y);
		}
	}

	bool LevelHandler::IsCooperativeGame() const
	{
		return true;
	}

	void LevelHandler::RegisterViewports()
	{
		// Viewports must be registered in reverse order (registered later = drawn earlier). The scene pass composites
		// everything to the screen, so it is registered first; the overlay pass must render its UI texture before the
		// scene pass reads it (to composite it into the scene buffer, or with a whole-picture rescale shader), so it is
		// registered after.
		_upscalePass.Register();
		if (_hudOverlayActive) {
			_hudUpscalePass.Register();
		}

		for (auto& viewport : _assignedViewports) {
#if defined(WITH_DYNAMIC_SPLITSCREEN)
			if (_dynamicSplitscreen != nullptr && !_dynamicSplitscreen->IsRendered(viewport.get())) {
				continue;
			}
#endif
			viewport->Register();
		}

		if (_tileMap != nullptr) {
			_tileMap->OnInitializeViewport();
		}
	}

#if defined(WITH_DYNAMIC_SPLITSCREEN)
	bool LevelHandler::ShouldUseDynamicSplitscreen() const
	{
		if (_assignedViewports.size() < 2 || _assignedViewports.size() > (std::size_t)Rendering::SplitscreenLayout::MaxViews) {
			return false;
		}
#	if defined(WITH_EDITOR)
		// Its tools need viewports that are shown whole
		if (IsEditorPlayTest()) {
			return false;
		}
#	endif
		switch (PreferencesCache::DynamicSplitscreen) {
			case DynamicSplitscreenMode::CooperationOnly: return IsCooperativeGame();
			case DynamicSplitscreenMode::AllGameModes: return true;
			default: return false;
		}
	}

	float LevelHandler::GetMaxDynamicZoom(Vector2i sceneBound) const
	{
		return Rendering::DynamicSplitscreen::GetMaxZoom(sceneBound, _maxViewSize, (std::int32_t)_assignedViewports.size());
	}

	bool LevelHandler::IsPlayerWaiting(Actors::ActorBase* player) const
	{
		return (player->_health <= 0 && !player->_renderer.IsDrawEnabled());
	}
#endif

	bool LevelHandler::OnConsoleCommand(StringView line)
	{
		if (line == "/help"_s) {
			_console->WriteLine(UI::MessageLevel::Echo, line);
			// TRANSLATORS: Reply to the /help command in the console, followed by a link to the website
			_console->WriteLine(UI::MessageLevel::Confirm, _("For more information, visit the official website:") + " \f[w:80]\f[c:#707070]https://de4th.dev/jazz2/help\f[/c]\f[/w]"_s);
			return true;
		}

#if defined(WITH_ANGELSCRIPT)
		// A level script of JJ2+ is told of what the player says (not of commands) and may keep it from being said
		if (_scripts != nullptr && !line.hasPrefix('/') && _scripts->OnLocalChat(line)) {
			return true;
		}
#endif

		return TryInvokeCheat(line);
	}

	void LevelHandler::OnKeyPressed(const KeyboardEvent& event)
	{
		_pressedKeys.set((std::size_t)event.Sym);

		if DEATH_UNLIKELY(_pauseMenu != nullptr) {
			_pauseMenu->OnKeyPressed(event);
		} else if DEATH_UNLIKELY(_console->IsVisible()) {
			_console->OnKeyPressed(event);
		}
	}

	void LevelHandler::OnKeyReleased(const KeyboardEvent& event)
	{
		_pressedKeys.reset((std::size_t)event.Sym);

		if DEATH_UNLIKELY(_pauseMenu != nullptr) {
			_pauseMenu->OnKeyReleased(event);
		}
	}

	void LevelHandler::ResetPressedKeys(bool fromKeyboard)
	{
		const KeyboardState& keyboard = theApplication().GetInputManager().GetKeyboardState();
		for (std::int32_t i = 0; i < (std::int32_t)Keys::Count; i++) {
			if (fromKeyboard && keyboard.IsKeyDown((Keys)i)) {
				_pressedKeys.set((std::size_t)i);
			} else {
				_pressedKeys.reset((std::size_t)i);
			}
		}
	}

	float LevelHandler::GetLevelTimeMult() const
	{
		float timeMult = theApplication().GetTimeMult();
#if defined(WITH_EDITOR)
		if DEATH_UNLIKELY(_playTestDebug != nullptr) {
			// The same as the objects of the level get, see Editor::PlayTestDebug::BeginFrame()
			timeMult = _playTestDebug->GetFrameTimeMult(timeMult);
		}
#endif
		return timeMult;
	}

	void LevelHandler::OnTextInput(const TextInputEvent& event)
	{
		if (_console->IsVisible()) {
			_console->OnTextInput(event);
		}
	}

#if defined(NCINE_HAS_TOUCH_CONTROLS)
	void LevelHandler::OnTouchEvent(const  TouchEvent& event)
	{
		if (event.Type == TouchEventType::Down || event.Type == TouchEventType::PointerDown) {
			_playerInputs[0].LastDevice = InputDeviceType::Touch;
		}

		if DEATH_UNLIKELY(_pauseMenu != nullptr) {
			_pauseMenu->OnTouchEvent(event);
		} else {
			if DEATH_UNLIKELY(_console->IsVisible()) {
				_console->OnTouchEvent(event, _viewSize);
			}
			_hud->OnTouchEvent(event, _overrideActions, _overrideMovement);
		}
	}
#endif

	void LevelHandler::AddActor(std::shared_ptr<Actors::ActorBase> actor)
	{
		actor->SetParent(_rootNode.get());

		if (!actor->GetState(Actors::ActorState::ForceDisableCollisions)) {
			actor->UpdateAABB();
			actor->_collisionProxyID = _collisions.CreateProxy(actor->AABB, actor.get(), actor->IsPassive());
		}

#if defined(WITH_ANGELSCRIPT)
		// The objects of events become objects of the level script, which may drive them by its own behaviors
		if (_scripts != nullptr) {
			_scripts->OnActorAdded(actor);
		}
#endif

		_actors.push_back(Death::move(actor));
	}

	std::shared_ptr<AudioBufferPlayer> LevelHandler::PlaySfx(Actors::ActorBase* self, StringView identifier, AudioBuffer* buffer, const Vector3f& pos, bool sourceRelative, float gain, float pitch, SfxFlags flags)
	{
		// Except for looping, the flags only matter to the remote peers - here the actor holds the instance it
		// started, and replaces or stops it itself
#if defined(WITH_AUDIO)
		bool looping = ((flags & SfxFlags::Looping) == SfxFlags::Looping);
		auto player = PlaySfxOnce(buffer, pos, sourceRelative, gain, pitch, looping);
		if (player != nullptr && !looping && !_activatingRestoredActors) {
			QueueSfxEchoes(buffer, pos, sourceRelative, gain, pitch);
		}
		return player;
#else
		return nullptr;
#endif
	}

#if defined(WITH_AUDIO)
	std::shared_ptr<AudioBufferPlayer> LevelHandler::PlaySfxOnce(AudioBuffer* buffer, const Vector3f& pos, bool sourceRelative, float gain, float pitch, bool looping)
	{
		if (buffer == nullptr) {
			return nullptr;
		}
		std::shared_ptr<AudioBufferPlayer> player;
		if (_assignedViewports.size() > 1) {
			player = std::make_shared<AudioBufferPlayerForSplitscreen>(buffer, _assignedViewports);
		} else {
			player = std::make_shared<AudioBufferPlayer>(buffer);
		}
		player->SetPosition(Vector3f(pos.X, pos.Y, 100.0f));
		player->SetGain(gain * PreferencesCache::MasterVolume * PreferencesCache::SfxVolume);
		player->SetSourceRelative(sourceRelative);
		player->SetLooping(looping);

		if (pos.Y >= _waterLevel) {
			player->SetLowPass(0.05f);
			player->SetPitch(pitch * 0.7f);
		} else {
			player->SetPitch(pitch);
		}

		if (_activatingRestoredActors) {
			_restoringSounds.push_back(player);
		} else {
			player->Play();
			_playingSounds.push_back(player);
		}
		return player;
	}

	void LevelHandler::QueueSfxEchoes(AudioBuffer* buffer, const Vector3f& pos, bool sourceRelative, float gain, float pitch)
	{
		// Two repeats a fifth of a second apart, each quieter, as a cave sounds
		constexpr std::int32_t EchoCount = 2;
		constexpr float EchoDelay = 0.2f * FrameTimer::FramesPerSecond;
		constexpr std::size_t MaxPendingEchoes = 64;
		if (_sfxEcho <= 0.0f || buffer == nullptr) {
			return;
		}
		float echoGain = gain;
		for (std::int32_t i = 1; i <= EchoCount && _sfxEchoes.size() < MaxPendingEchoes; i++) {
			echoGain *= 0.4f * _sfxEcho;
			_sfxEchoes.push_back({ buffer, Vector2f(pos.X, pos.Y), echoGain, pitch, EchoDelay * float(i), sourceRelative });
		}
	}
#endif

	void LevelHandler::SetSfxEcho(float strength)
	{
#if defined(WITH_AUDIO)
		_sfxEcho = std::clamp(strength, 0.0f, 1.0f);
		if (_sfxEcho <= 0.0f) {
			_sfxEchoes.clear();
		}
#endif
	}

	float LevelHandler::GetSfxEcho() const
	{
#if defined(WITH_AUDIO)
		return _sfxEcho;
#else
		return 0.0f;
#endif
	}

	void LevelHandler::StopSfx(Actors::ActorBase* self, StringView identifier, AudioBufferPlayer* player)
	{
#if defined(WITH_AUDIO)
		if (player != nullptr) {
			player->Stop();
		}
#endif
	}

	std::shared_ptr<AudioBufferPlayer> LevelHandler::PlayCommonSfx(StringView identifier, const Vector3f& pos, float gain, float pitch)
	{
#if defined(WITH_AUDIO)
		auto it = _commonResources->Sounds.find(String::nullTerminatedView(identifier));
		if (it != _commonResources->Sounds.end() && ContentResolver::Get().ResolveSound(it->second)) {
			std::int32_t idx = (it->second.Buffers.size() > 1 ? Random().Next(0, (std::int32_t)it->second.Buffers.size()) : 0);
			auto* buffer = &it->second.Buffers[idx]->Buffer;
			auto player = PlaySfxOnce(buffer, pos, false, gain, pitch, false);
			if (!_activatingRestoredActors) {
				QueueSfxEchoes(buffer, pos, false, gain, pitch);
			}
			return player;
		}
#endif
		return nullptr;
	}

	void LevelHandler::WarpCameraToTarget(Actors::ActorBase* actor, bool fast)
	{
		for (auto& viewport : _assignedViewports) {
			if (viewport->_targetActor == actor) {
				viewport->WarpCameraToTarget(fast);
			}
		}
	}

	bool LevelHandler::IsPositionEmpty(Actors::ActorBase* self, const AABBf& aabb, TileCollisionParams& params, Actors::ActorBase** collider)
	{
		*collider = nullptr;

		if (self->GetState(Actors::ActorState::CollideWithSuspendTiles)) {
			params.DestructType |= TileDestructType::SuspendTiles;
		}
		if (self->GetState(Actors::ActorState::CollideWithTileset)) {
			if (_tileMap != nullptr) {
				if (self->GetState(Actors::ActorState::CollideWithTilesetReduced) && aabb.B - aabb.T >= 20.0f) {
					// If hitbox height is larger than 20px, check bottom and top separately (and top only if going upwards)
					AABBf aabbTop = aabb;
					aabbTop.B = aabbTop.T + 6.0f;
					AABBf aabbBottom = aabb;
					aabbBottom.T = aabbBottom.B - std::max(14.0f, (aabb.B - aabb.T) - 10.0f);
					bool legacyHead = (aabb.B - aabb.T >= 23.0f && self->GetState(Actors::ActorState::CollideWithTilesetLegacy));
					if (!_tileMap->IsTileEmpty(aabbBottom, params)) {
						bool blocked = true;
						if (legacyHead && params.Downwards) {
							// One-way tiles stop only the feet on their way down, as measured in JJ2+
							TileDestructType suspendTiles = (params.DestructType & TileDestructType::SuspendTiles);
							TileCollisionParams solidParams = { suspendTiles, false };
							if (_tileMap->IsTileEmpty(aabbBottom, solidParams)) {
								AABBf aabbFeet = aabbBottom;
								aabbFeet.T = std::min(aabb.B, self->AABBInner.B) - 4.0f;
								TileCollisionParams feetParams = { suspendTiles, true };
								blocked = !_tileMap->IsTileEmpty(aabbFeet, feetParams);
							}
						}
						if (blocked) {
							return false;
						}
					}
					if (!params.Downwards) {
						params.Downwards = false;
						if (legacyHead) {
							// No gap between the parts for a head to slip into a ceiling
							aabbTop.B = std::max(aabbTop.B, aabbBottom.T);
						}
						if (!_tileMap->IsTileEmpty(aabbTop, params)) {
							return false;
						}
					} else if (legacyHead) {
						// A player with the head in a ceiling (warped there) doesn't fall until it's out of it, no move puts it there and one-way tiles let it through, as measured in JJ2+
						AABBf aabbHead = aabb;
						aabbHead.T = aabb.B - 23.0f;
						aabbHead.B = aabbBottom.T;
						AABBf currentHead = self->AABBInner;
						currentHead.T = currentHead.B - 23.0f;
						currentHead.B = aabbHead.B + (currentHead.B - aabb.B);
						// Out of it at once if the speed of a whole step gets it there, the game moves by smaller steps
						AABBf nextHead = currentHead + Vector2f(0.0f, std::max(self->GetSpeed().Y, 0.0f));
						TileCollisionParams headParams = { TileDestructType::None, false };
						if (aabbHead.B > aabbHead.T && !_tileMap->IsTileEmpty(aabbHead, headParams) &&
							(_tileMap->IsTileEmpty(currentHead, headParams) || !_tileMap->IsTileEmpty(nextHead, headParams))) {
							return false;
						}
					}
				} else {
					if (!_tileMap->IsTileEmpty(aabb, params)) {
						return false;
					}
				}
			}
		}

		// Check for solid objects
		if (self->GetState(Actors::ActorState::CollideWithSolidObjects)) {
			Actors::ActorBase* colliderActor = nullptr;
			FindCollisionActorsByAABB(self, aabb, [self, &colliderActor, &params](Actors::ActorBase* actor) -> bool {
				if ((actor->GetState() & (Actors::ActorState::IsSolidObject | Actors::ActorState::IsDestroyed)) != Actors::ActorState::IsSolidObject) {
					return true;
				}
				if (self->GetState(Actors::ActorState::ExcludeSimilar) && actor->GetState(Actors::ActorState::ExcludeSimilar)) {
					// If both objects have ExcludeSimilar, ignore it
					return true;
				}
				if (self->GetState(Actors::ActorState::CollideWithSolidObjectsBelow) &&
					self->AABBInner.B > (actor->AABBInner.T + actor->AABBInner.B) * 0.5f) {
					return true;
				}

				auto* solidObject = runtime_cast<Actors::SolidObjectBase>(actor);
				if (solidObject == nullptr || !solidObject->IsOneWay || params.Downwards) {
#if defined(WITH_ANGELSCRIPT)
					// An object a level script drives may handle the collision itself, it stays solid
					if (Actors::ActorBase::HandleCollisionByOverride(self, actor)) {
						colliderActor = actor;
						return false;
					}
#endif
					if (!self->OnHandleCollision(actor) && !actor->OnHandleCollision(self)) {
						colliderActor = actor;
						return false;
					}
				}

				return true;
			});

			*collider = colliderActor;
		}

		return (*collider == nullptr);
	}

	void LevelHandler::FindCollisionActorsByAABB(const Actors::ActorBase* self, const AABBf& aabb, Function<bool(Actors::ActorBase*)>&& callback)
	{
		struct QueryHelper {
			const LevelHandler* Handler;
			const Actors::ActorBase* Self;
			const AABBf& AABB;
			Function<bool(Actors::ActorBase*)>& Callback;

			bool OnCollisionQuery(std::int32_t nodeId) {
				Actors::ActorBase* actor = (Actors::ActorBase*)Handler->_collisions.GetUserData(nodeId);
				if (Self == actor || (actor->GetState() & (Actors::ActorState::CollideWithOtherActors | Actors::ActorState::IsDestroyed)) != Actors::ActorState::CollideWithOtherActors) {
					return true;
				}
				if (actor->IsCollidingWith(AABB)) {
					return Callback(actor);
				}
				return true;
			}
		};

		QueryHelper helper = { this, self, aabb, callback };
		_collisions.Query(&helper, aabb);
	}

	void LevelHandler::FindCollisionActorsByRadius(float x, float y, float radius, Function<bool(Actors::ActorBase*)>&& callback)
	{
		AABBf aabb = AABBf(x - radius, y - radius, x + radius, y + radius);
		float radiusSquared = (radius * radius);

		struct QueryHelper {
			const LevelHandler* Handler;
			const float x, y;
			const float RadiusSquared;
			Function<bool(Actors::ActorBase*)>& Callback;

			bool OnCollisionQuery(std::int32_t nodeId) {
				Actors::ActorBase* actor = (Actors::ActorBase*)Handler->_collisions.GetUserData(nodeId);
				if ((actor->GetState() & (Actors::ActorState::CollideWithOtherActors | Actors::ActorState::IsDestroyed)) != Actors::ActorState::CollideWithOtherActors) {
					return true;
				}

				// Find the closest point to the circle within the rectangle
				float closestX = std::clamp(x, actor->AABB.L, actor->AABB.R);
				float closestY = std::clamp(y, actor->AABB.T, actor->AABB.B);

				// Calculate the distance between the circle's center and this closest point
				float distanceX = (x - closestX);
				float distanceY = (y - closestY);

				// If the distance is less than the circle's radius, an intersection occurs
				float distanceSquared = (distanceX * distanceX) + (distanceY * distanceY);
				if (distanceSquared < RadiusSquared) {
					return Callback(actor);
				}

				return true;
			}
		};

		QueryHelper helper = { this, x, y, radiusSquared, callback };
		_collisions.Query(&helper, aabb);
	}

	void LevelHandler::GetCollidingPlayers(const AABBf& aabb, Function<bool(Actors::ActorBase*)>&& callback)
	{
		for (auto& player : _players) {
			if (aabb.Overlaps(player->AABB)) {
				if (!callback(player)) {
					break;
				}
			}
		}
	}

	void LevelHandler::BroadcastTriggeredEvent(Actors::ActorBase* initiator, EventType eventType, std::uint8_t* eventParams)
	{
		switch (eventType) {
			case EventType::AreaActivateBoss: {
				if (_activeBoss == nullptr && _nextLevelType == ExitType::None) {
					for (auto& actor : _actors) {
						_activeBoss = runtime_cast<Actors::Bosses::BossBase>(actor);
						if (_activeBoss != nullptr) {
							break;
						}
					}

					if (_activeBoss == nullptr) {
#if defined(WITH_ANGELSCRIPT)
						// A boss of a script is an object the script drives, it only learns the boss is activated
						bool wasActivated = (_scripts != nullptr && _scripts->IsBossAreaActivated());
						if (_scripts != nullptr && _scripts->OnBossAreaActivated()) {
							if (!wasActivated) {
								// The other players join the fight, as with a boss of the game
								HandleBossActivated(nullptr, initiator);
							}
							if (eventParams != nullptr) {
								BeginPlayMusic(StringView((const char*)eventParams, strnlen((const char*)eventParams, 16)));
							}
							return;
						}
#endif
						// No boss was found, it's probably a bug in the level, so go to the next level
						LOGW("No boss was found, skipping to the next level");
						BeginLevelChange(nullptr, ExitType::Boss);
						return;
					}

					if (_activeBoss->OnActivatedBoss()) {
						HandleBossActivated(_activeBoss.get(), initiator);

						if (eventParams != nullptr) {
							size_t musicPathLength = strnlen((const char*)eventParams, 16);
							StringView musicPath((const char*)eventParams, musicPathLength);
							BeginPlayMusic(musicPath);
						}
					}
				}
				break;
			}
			case EventType::AreaCallback: {
#if defined(WITH_ANGELSCRIPT)
				if (_scripts != nullptr) {
					_scripts->OnLevelCallback(initiator, eventParams);
				}
#endif
				break;
			}
			case EventType::ModifierSetWater: {
				// TODO: Implement Lighting
				float target = (float)Actors::EventParamsReader(eventParams).GetUint16(0);
				if (target <= 0.0f && initiator != nullptr) {
					// No height puts the water 15 px into the tile the player stands in
					target = std::floor(initiator->GetPos().Y / 32.0f) * 32.0f + 15.0f;
				}
				_waterLevelTarget = target;
				if (eventParams[2] != 0) {
					_waterLevel = target;
				}
				break;
			}
		}

		for (auto& actor : _actors) {
			actor->OnTriggeredEvent(eventType, eventParams);
		}
	}

	void LevelHandler::BeginLevelChange(Actors::ActorBase* initiator, ExitType exitType, StringView nextLevel)
	{
		if (_nextLevelType != ExitType::None) {
			return;
		}

		// A special level returns back to the level it was entered from once it's completed, so the current state
		// has to be remembered now, before the players start leaving
		if (CanUseLevelStateSnapshots() && !ReturnsFromSecretLevel(exitType)) {
			String targetLevel = ResolveNextLevelName(exitType, nextLevel);
			bool secretExit = IsSecretExit(exitType);
			if (!targetLevel.empty() && !StringUtils::equalsIgnoreCase(targetLevel, _levelName) && (secretExit || IsReturnLevel(targetLevel))) {
				MemoryStream dest(64 * 1024);
				SerializeLevelState(dest, targetLevel, secretExit);
				auto state = std::make_shared<LevelStateSnapshot>();
				AssignSnapshotData(*state, dest);
				_leftLevelState = Death::move(state);
				LOGI("Level \"{}\" is a special level, the current state was saved ({} bytes)", targetLevel, _leftLevelState->size());
			}
		}

		_nextLevelName = nextLevel;
		_nextLevelType = exitType;
		
		if ((exitType & ExitType::FastTransition) == ExitType::FastTransition) {
			ExitType exitTypeMasked = (exitType & ExitType::TypeMask);
			if (exitTypeMasked == ExitType::Warp || exitTypeMasked == ExitType::Bonus || exitTypeMasked == ExitType::Boss) {
				_nextLevelTime = 70.0f;
			} else {
				_nextLevelTime = 0.0f;
			}
		} else {
			_nextLevelTime = 360.0f;

			if (_hud != nullptr) {
				_hud->BeginFadeOut(_nextLevelTime - 40.0f);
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
		}

		for (auto player : _players) {
			player->OnLevelChanging(initiator, exitType);
		}
	}

	void LevelHandler::HandleScriptLevelChange(ExitType exitType, StringView nextLevel)
	{
		BeginLevelChange(nullptr, exitType, nextLevel);
	}

	bool LevelHandler::CanTakeLevelExit(ExitType exitType, StringView nextLevel) const
	{
		if (_completedSpecialLevels.empty() || ReturnsFromSecretLevel(exitType)) {
			return true;
		}

		// The player already returned from the special level, so it cannot be entered again
		String targetLevel = ResolveNextLevelName(exitType, nextLevel);
		for (const String& level : _completedSpecialLevels) {
			if (StringUtils::equalsIgnoreCase(level, targetLevel)) {
				return false;
			}
		}
		return true;
	}

	void LevelHandler::SendPacket(const Actors::ActorBase* self, ArrayView<const std::uint8_t> data)
	{
		// Packet cannot be sent anywhere in local sessions
	}

	void LevelHandler::HandleBossActivated(Actors::Bosses::BossBase* boss, Actors::ActorBase* initiator)
	{
		// Used only in derived classes
	}

	void LevelHandler::HandleLevelChange(LevelInitialization&& levelInit)
	{
		_root->ChangeLevel(Death::move(levelInit));
	}

	void LevelHandler::HandleGameOver(Actors::Player* player)
	{
		LevelInitialization levelInit;
		PrepareNextLevelInitialization(levelInit);
		levelInit.LevelName = ":gameover"_s;
		HandleLevelChange(Death::move(levelInit));
	}

	bool LevelHandler::HandlePlayerDied(Actors::Player* player)
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			_scripts->OnPlayerDied(player, nullptr);
		}
#endif

		if (_activeBoss != nullptr) {
			if (_activeBoss->OnPlayerDied()) {
				_activeBoss = nullptr;
			}

			// Warp all other players to checkpoint without transition to avoid issues
			for (auto* otherPlayer : _players) {
				if (otherPlayer != player) {
					otherPlayer->WarpToCheckpoint();
				}
			}
		}

		RollbackToCheckpoint(player);

		// Single player can respawn immediately
		return true;
	}

	void LevelHandler::HandlePlayerWarped(Actors::Player* player, Vector2f prevPos, WarpFlags flags)
	{
		if ((flags & WarpFlags::Fast) == WarpFlags::Fast) {
			WarpCameraToTarget(player, true);
		} else {
			Vector2f pos = player->GetPos();
			if ((prevPos - pos).Length() > 250.0f) {
				WarpCameraToTarget(player);
			}
		}
	}

	void LevelHandler::HandlePlayerPushed(Actors::Player* player, float controlLossTime)
	{
		// Only a non-local session has a client to tell
	}

	void LevelHandler::HandlePlayerCoins(Actors::Player* player, std::int32_t prevCount, std::int32_t newCount)
	{
		// Coins are shared in cooperation, add it also to all other local players
		if (prevCount < newCount) {
			std::int32_t increment = (newCount - prevCount);
			for (auto current : _players) {
				if (current != player) {
					current->AddCoinsInternal(increment);
				}
			}
		}

		if (_hud != nullptr) {
			_hud->ShowCoins(newCount);
		}
	}

	void LevelHandler::HandlePlayerGems(Actors::Player* player, std::uint8_t gemType, std::int32_t prevCount, std::int32_t newCount)
	{
		if (_hud != nullptr) {
			_hud->ShowGems(gemType, newCount);
		}
	}

	bool LevelHandler::HandlePlayerFire(Actors::Player* player, WeaponType weaponType)
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			return _scripts->FirePlayerWeapon(player, weaponType);
		}
#endif
		return false;
	}

	bool LevelHandler::HandleShotHitWall(Actors::Weapons::ShotBase* shot, const AABBf& box)
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			return _scripts->HitObjectsBeforeWall(shot, box);
		}
#endif
		return false;
	}

	const WeaponDefinition& LevelHandler::GetWeaponDefinition(WeaponType weaponType) const
	{
		if (weaponType >= WeaponType::Count) {
			static const WeaponDefinition None = WeaponDefinition::MakeDefault(WeaponType::Unknown);
			return None;
		}
		return _weapons.Weapons[std::int32_t(weaponType)];
	}

	bool LevelHandler::IsStockWeapon(WeaponType weaponType) const
	{
		if (GetWeaponDefinition(weaponType).Kind != WeaponKind::Stock) {
			return false;
		}
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr && _scripts->HasBulletBehavior(weaponType)) {
			return false;
		}
#endif
		return true;
	}

	bool LevelHandler::IsScriptedWeapon(WeaponType weaponType) const
	{
#if defined(WITH_ANGELSCRIPT)
		return (_scripts != nullptr && _scripts->IsScriptedWeapon(weaponType));
#else
		return false;
#endif
	}

	bool LevelHandler::IsPlayerWriting(const Actors::Player* player) const
	{
		std::int32_t playerIndex = player->GetPlayerIndex();
		return ((IsInputTaken() || (_console != nullptr && _console->IsVisible())) && playerIndex >= 0 && playerIndex < std::int32_t(arraySize(_playerInputs)) &&
			_playerInputs[playerIndex].LastDevice != InputDeviceType::Gamepad);
	}

	WeaponDefinition* LevelHandler::GetWritableWeaponDefinition(WeaponType weaponType)
	{
		return (weaponType < WeaponType::Count ? &_weapons.Weapons[std::int32_t(weaponType)] : nullptr);
	}

	void LevelHandler::SetCheckpoint(Actors::Player* player, Vector2f pos)
	{
		_checkpointFrames = GetElapsedFrames();

		// All players will be respawned at the checkpoint, so also set the same ambient light. It's taken from the
		// activating player rather than from its viewport, so it's correct on a dedicated server too.
		float ambientLight = (player != nullptr ? player->GetCurrentAmbientLight() : _defaultAmbientLight.W);

		for (auto& player : _players) {
			player->SetCheckpoint(pos, ambientLight);
		}

		if (IsLocalSession()) {
			_eventMap->CreateCheckpointForRollback();
			_tileMap->CreateCheckpointForRollback();
#if defined(WITH_ANGELSCRIPT)
			if (_scripts != nullptr) {
				_scripts->OnCheckpointCreated();
			}
#endif
			// The checkpoint is activated in the middle of the frame, actors are stored once they're all updated
			_checkpointSnapshotPending = true;
		}
	}

	void LevelHandler::RollbackToCheckpoint(Actors::Player* player)
	{
		// Reset the camera, also a freeze of a script (JJ2+ lets it go on death)
		LimitCameraView(player, player->_pos, 0, 0);
		OverrideCameraView(player, CameraOverride::Follow, 0.0f, CameraOverride::Follow, 0.0f, false, true);

		WarpCameraToTarget(player);

		if (IsLocalSession() && CanUseLevelStateSnapshots() && (_checkpointSnapshotPending || !_checkpointSnapshot.empty())) {
			if (_checkpointSnapshotPending) {
				CreateCheckpointSnapshot();
			}

			// All actors are destroyed and resurrected exactly as they were at the checkpoint
			for (auto& actor : _actors) {
				if (runtime_cast<Actors::Player>(actor) == nullptr && !actor->GetState(Actors::ActorState::PreserveOnRollback)) {
					actor->_state |= Actors::ActorState::IsDestroyed;
				}
			}

			bool bossDefeated = false, bossFromEvent = false;
			Vector2i bossTile;
			if (_activeBoss != nullptr && _activeBoss->GetState(Actors::ActorState::IsDestroyed)) {
				_activeBoss->OnDeactivatedBoss();
				bossDefeated = _activeBoss->IsDefeated();
				bossFromEvent = _activeBoss->GetState(Actors::ActorState::IsCreatedFromEventMap);
				bossTile = _activeBoss->_originTile;
				_activeBoss = nullptr;
			}

			_eventMap->RollbackToCheckpoint(false);
			_tileMap->RollbackToCheckpoint();
			// Some objects derive their phase from the elapsed time when they're spawned
			_elapsedFrames = _checkpointFrames;
			RestoreCheckpointSnapshot();

			if (bossDefeated) {
				// A boss defeated before the checkpoint doesn't come back, nothing else would end the level then, one defeated
				// after it has its event again and is spawned later
				_endsAfterBoss = !(bossFromEvent && _eventMap->HasEventByPosition(bossTile.X, bossTile.Y));
				for (const auto& actor : _actors) {
					if (!actor->GetState(Actors::ActorState::IsDestroyed) && runtime_cast<Actors::Bosses::BossBase>(actor) != nullptr) {
						_endsAfterBoss = false;
						break;
					}
				}
			}
		} else if (IsLocalSession()) {
			for (auto& actor : _actors) {
				// Despawn all actors that were created after the last checkpoint
				if (actor->_spawnFrames > _checkpointFrames && !actor->GetState(Actors::ActorState::PreserveOnRollback)) {
					if ((actor->_state & (Actors::ActorState::IsCreatedFromEventMap | Actors::ActorState::IsFromGenerator)) != Actors::ActorState::None) {
						Vector2i originTile = actor->_originTile;
						if ((actor->_state & Actors::ActorState::IsFromGenerator) == Actors::ActorState::IsFromGenerator) {
							_eventMap->ResetGenerator(originTile.X, originTile.Y);
						}

						_eventMap->Deactivate(originTile.X, originTile.Y);
					}

					actor->_state |= Actors::ActorState::IsDestroyed;
				}
			}

			_eventMap->RollbackToCheckpoint();
			// Don't rollback the tilemap in local sessions for now
			//_tileMap->RollbackToCheckpoint();
			_elapsedFrames = _checkpointFrames;
		}

		BeginPlayMusic(_musicDefaultPath);

#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			_scripts->OnLevelReload();
		}
#endif
	}

	void LevelHandler::HandleActivateSugarRush(Actors::Player* player)
	{
#if defined(WITH_AUDIO)
		if (_sugarRushMusic != nullptr) {
			return;
		}

		auto it = _commonResources->Sounds.find(String::nullTerminatedView("SugarRush"_s));
		if (it != _commonResources->Sounds.end() && ContentResolver::Get().ResolveSound(it->second)) {
			std::int32_t idx = (it->second.Buffers.size() > 1 ? Random().Next(0, (std::int32_t)it->second.Buffers.size()) : 0);
			_sugarRushMusic = _playingSounds.emplace_back(std::make_shared<AudioBufferPlayer>(&it->second.Buffers[idx]->Buffer));
			_sugarRushMusic->SetPosition(Vector3f(0.0f, 0.0f, 100.0f));
			_sugarRushMusic->SetGain(PreferencesCache::MasterVolume * PreferencesCache::MusicVolume);
			_sugarRushMusic->SetSourceRelative(true);
			_sugarRushMusic->Play();

			if (_music != nullptr) {
				_music->Pause();
			}
		}
#endif
	}

	void LevelHandler::HandleCreateParticleDebrisOnPerish(const Actors::ActorBase* self, Actors::ParticleDebrisEffect effect, Vector2f speed)
	{
		// Used only in derived classes
	}

	bool LevelHandler::IsEventSpawnSuppressed(EventType type, const std::uint8_t* params)
	{
#if defined(WITH_ANGELSCRIPT)
		return (_scripts != nullptr && _scripts->IsEventTemplateInactive(type, params));
#else
		return false;
#endif
	}

	void LevelHandler::HandleCreateSpriteDebris(const Actors::ActorBase* self, AnimState state, std::int32_t count, float elasticity, bool vanishAtRest)
	{
		// Used only in derived classes
	}

	void LevelHandler::HandleCreateEffect(const Effects::EffectEvent& e)
	{
		// Those of far players would take the place of the ones that are seen on a server
		auto* effects = GetEffects();
		if (effects != nullptr && IsNearView(e.Pos)) {
			effects->Spawn(e);
		}
	}

	void LevelHandler::ShowLevelText(StringView text, Actors::ActorBase* initiator)
	{
		// No HUD in a level without players (see IsSandbox())
		if (_hud != nullptr) {
			_hud->ShowLevelText(text);
		}
	}

	StringView LevelHandler::GetLevelText(std::uint32_t textId, std::int32_t index, std::uint32_t delimiter)
	{
		if (textId >= _levelTexts.size()) {
			return {};
		}

		StringView text = _levelTexts[textId];
		// The level's own translation to the language of the game comes first, without one the text may be in
		// the translations of the game, looked up by the level name below
		bool translated = false;
		if (!_localizedLevelTexts.empty()) {
			StringView language = (PreferencesCache::Language[0] != '\0' ? StringView(PreferencesCache::Language) : "en"_s);
			const LocalizedLevelTexts* localized = Formats::LevelTextsChunk::Find(_localizedLevelTexts, language);
			if (localized != nullptr && textId < localized->Texts.size() && !localized->Texts[textId].empty()) {
				text = localized->Texts[textId];
				translated = true;
			}
		}
		std::int32_t textSize = (std::int32_t)text.size();

		if (textSize > 0 && index >= 0) {
			std::int32_t delimiterCount = 0;
			std::int32_t start = 0;
			std::int32_t idx = 0;
			do {
				Pair<char32_t, std::size_t> cursor = Death::Utf8::NextChar(text, idx);

				if (cursor.first() == delimiter) {
					if (delimiterCount == index - 1) {
						start = idx + 1;
					} else if (delimiterCount == index) {
						return StringView(text.data() + start, idx - start);
					}
					delimiterCount++;
				}

				idx = (std::int32_t)cursor.second();
			} while (idx < textSize);

			if (delimiterCount == index) {
				return StringView(text.data() + start, text.size() - start);
			} else {
				return {};
			}
		}

		return (translated ? text : _x(_levelName, text.data()));
	}

	void LevelHandler::OverrideLevelText(std::uint32_t textId, StringView value)
	{
		if DEATH_UNLIKELY(textId >= Formats::LevelTextsChunk::MaxTexts) {
			return;
		}

		// The text set now is shown as it is, a translation of the one it replaces would hide it
		for (LocalizedLevelTexts& localized : _localizedLevelTexts) {
			if (textId < localized.Texts.size()) {
				localized.Texts[textId] = {};
			}
		}

		if (textId >= _levelTexts.size()) {
			if (value.empty()) {
				return;
			}

			_levelTexts.resize(textId + 1);
		}

		_levelTexts[textId] = value;
	}

	StringView LevelHandler::GetScriptText(std::uint32_t textId)
	{
		return (textId < _scriptTexts.size() && !_scriptTexts[textId].empty() ? StringView(_scriptTexts[textId]) : GetLevelText(textId));
	}

	void LevelHandler::OverrideScriptText(std::uint32_t textId, StringView value)
	{
		if DEATH_UNLIKELY(textId >= Formats::LevelTextsChunk::MaxTexts) {
			return;
		}

		if (textId >= _scriptTexts.size()) {
			_scriptTexts.resize(textId + 1);
		}
		_scriptTexts[textId] = value;
	}

	bool LevelHandler::PlayerActionPressed(Actors::Player* player, PlayerAction action, bool includeGamepads)
	{
		bool isGamepad;
		return PlayerActionPressed(player, action, includeGamepads, isGamepad);
	}

	bool LevelHandler::PlayerActionPressed(Actors::Player* player, PlayerAction action, bool includeGamepads, bool& isGamepad)
	{
		if (_console->IsVisible() && action != PlayerAction::Menu && action != PlayerAction::Console) {
			return false;
		}

		isGamepad = false;
		std::int32_t playerIndex = (player ? player->GetPlayerIndex() : 0);
		auto& input = _playerInputs[playerIndex];
		if ((input.PressedActions & (1ull << (std::int32_t)action)) != 0) {
			isGamepad = (input.PressedActions & (1ull << (32 + (std::int32_t)action))) != 0;
			return true;
		}

		return false;
	}

	bool LevelHandler::PlayerActionHit(Actors::Player* player, PlayerAction action, bool includeGamepads)
	{
		bool isGamepad;
		return PlayerActionHit(player, action, includeGamepads, isGamepad);
	}

	bool LevelHandler::PlayerActionHit(Actors::Player* player, PlayerAction action, bool includeGamepads, bool& isGamepad)
	{
		if (_console->IsVisible() && action != PlayerAction::Menu && action != PlayerAction::Console) {
			return false;
		}

		isGamepad = false;
		std::int32_t playerIndex = (player ? player->GetPlayerIndex() : 0);
		auto& input = _playerInputs[playerIndex];
		if ((input.PressedActions & (1ull << (std::int32_t)action)) != 0 && (input.PressedActionsLast & (1ull << (std::int32_t)action)) == 0) {
			isGamepad = (input.PressedActions & (1ull << (32 + (std::int32_t)action))) != 0;
			return true;
		}

		return false;
	}

	float LevelHandler::PlayerHorizontalMovement(Actors::Player* player)
	{
		if (_console->IsVisible()) {
			return 0.0f;
		}

		auto& input = _playerInputs[player->GetPlayerIndex()];
		return (input.Frozen ? input.FrozenMovement.X : input.RequiredMovement.X);
	}

	float LevelHandler::PlayerVerticalMovement(Actors::Player* player)
	{
		if (_console->IsVisible()) {
			return 0.0f;
		}

		auto& input = _playerInputs[player->GetPlayerIndex()];
		return (input.Frozen ? input.FrozenMovement.Y : input.RequiredMovement.Y);
	}

	void LevelHandler::PlayerExecuteRumble(Actors::Player* player, StringView rumbleEffect)
	{
#if defined(NCINE_HAS_GAMEPAD_RUMBLE)
		auto it = _rumbleEffects.find(String::nullTerminatedView(rumbleEffect));
		if (it == _rumbleEffects.end()) {
			return;
		}

		std::int32_t joyIdx = ControlScheme::GetGamepadForPlayer(player->GetPlayerIndex());
		if (joyIdx >= 0) {
			// The bindings refer to mapped gamepads in order (see UpdatePressedActions()), not to joystick IDs
			auto& input = theApplication().GetInputManager();
			for (std::int32_t i = 0; i < JoyMapping::MaxNumJoysticks; i++) {
				if (input.IsJoyMapped(i) && joyIdx-- == 0) {
					_rumble.ExecuteEffect(i, it->second);
					break;
				}
			}
		}
#endif
	}

	bool LevelHandler::SerializeResumableToStream(Stream& dest)
	{
		// The level exactly as it is now, its checkpoint included (since v7)
		std::uint8_t flags = 0;
		if (_isReforged) flags |= 0x01;
		if (_cheatsUsed) flags |= 0x02;
		dest.WriteValue<std::uint8_t>(flags);
		dest.WriteVariableUint64(_elapsedMillisecondsBegin + (std::uint64_t)(_elapsedFrames * FrameTimer::SecondsPerFrame * 1000.0f));

		MemoryStream state(64 * 1024);
		SerializeLevelState(state, {}, false);
		dest.WriteVariableUint32((std::uint32_t)state.GetSize());
		dest.Write(state.GetBuffer(), state.GetSize());

		// What a special level doesn't take over, so it isn't in the state of the level
		dest.WriteValue<std::uint8_t>((std::uint8_t)_players.size());
		for (Actors::Player* player : _players) {
			MemoryStream transientState(32);
			StateArchive ar(transientState, false);
			player->PersistTransientState(ar);
			dest.WriteValue<std::uint8_t>(player->GetPlayerIndex());
			dest.WriteVariableUint32((std::uint32_t)transientState.GetSize());
			dest.Write(transientState.GetBuffer(), transientState.GetSize());
		}

		// The boss is stored with the other objects in the middle of its fight, which goes on with it, a defeated one only ends the level
		Actors::Bosses::BossBase* boss = _activeBoss.get();
		if (_endsAfterBoss || (_nextLevelType & ExitType::TypeMask) == ExitType::Boss || (boss != nullptr && boss->IsDefeated() && !boss->CountsDownDeath())) {
			dest.WriteValue<std::uint8_t>(2);
		} else if (boss != nullptr && !boss->GetState(Actors::ActorState::IsDestroyed) && boss->GetHealth() > 0) {
			dest.WriteValue<std::uint8_t>(1);
			dest.WriteVariableInt32(boss->_originTile.X);
			dest.WriteVariableInt32(boss->_originTile.Y);
		} else {
			dest.WriteValue<std::uint8_t>(0);
		}

		// Where the music is, a module by its position in the order list, another stream by its frame
#if defined(WITH_AUDIO)
		AudioModuleState moduleState = {};
		std::int64_t musicFrame = (_music != nullptr ? _music->GetPlaybackPosition() : -1);
		if (_music != nullptr && _music->GetModuleState(moduleState)) {
			dest.WriteValue<std::uint8_t>(1);
			dest.WriteVariableInt32(moduleState.Order);
			dest.WriteVariableInt32(moduleState.Row);
		} else if (musicFrame >= 0) {
			dest.WriteValue<std::uint8_t>(2);
			dest.WriteVariableUint64(std::uint64_t(musicFrame));
		} else
#endif
		{
			dest.WriteValue<std::uint8_t>(0);
		}
		return true;
	}

	bool LevelHandler::Initialize(Stream& src)
	{
		ZoneScopedC(0x4876AF);

		std::uint8_t flags = src.ReadValue<std::uint8_t>();
		LevelInitialization levelInit;
		levelInit.IsReforged = ((flags & 0x01) != 0);
		levelInit.CheatsUsed = ((flags & 0x02) != 0);
		levelInit.ElapsedMilliseconds = src.ReadVariableUint64();
		for (auto& carryOver : levelInit.PlayerCarryOvers) {
			carryOver.Type = PlayerType::None;
		}

		LevelStateSnapshot state;
		if (!ReadSnapshotData(src, state)) {
			LOGE("Cannot resume the level, the saved state is damaged");
			return false;
		}
		if (!InitializeFromLevelState(state, levelInit)) {
			return false;
		}

		LevelStateSnapshot transientState;
		std::uint32_t playerCount = src.ReadValue<std::uint8_t>();
		for (std::uint32_t i = 0; i < playerCount; i++) {
			std::uint8_t playerIndex = src.ReadValue<std::uint8_t>();
			if (!ReadSnapshotData(src, transientState)) {
				LOGW("Saved state of level \"{}\" is damaged, it's resumed without the effects of the players", _levelName);
				return true;
			}
			for (Actors::Player* player : _players) {
				if (player->GetPlayerIndex() == playerIndex) {
					MemoryStream playerSrc(transientState.data(), (std::int64_t)transientState.size());
					StateArchive ar(playerSrc, true);
					player->PersistTransientState(ar);
					if (ar.HasError() || playerSrc.GetPosition() != playerSrc.GetSize()) {
						LOGW("Effects of player {} in level \"{}\" aren't restored", playerIndex, _levelName);
					}
					break;
				}
			}
		}

		std::uint8_t bossKind = src.ReadValue<std::uint8_t>();
		if (bossKind == 2) {
			_endsAfterBoss = true;
		} else if (bossKind != 0) {
			// The boss restored its fight itself, it's only the active one again (OnActivatedBoss() would start it over)
			Vector2i bossTile;
			bossTile.X = src.ReadVariableInt32();
			bossTile.Y = src.ReadVariableInt32();
			for (const auto& actor : _actors) {
				if (actor->_originTile == bossTile && !actor->GetState(Actors::ActorState::IsDestroyed) &&
					runtime_cast<Actors::Bosses::BossBase>(actor) != nullptr) {
					_activeBoss = std::static_pointer_cast<Actors::Bosses::BossBase>(actor);
					HandleBossActivated(_activeBoss.get(), nullptr);
					break;
				}
			}
		}

		std::uint8_t musicPositionKind = src.ReadValue<std::uint8_t>();
		if (musicPositionKind == 1) {
			std::int32_t order = src.ReadVariableInt32();
			std::int32_t row = src.ReadVariableInt32();
#if defined(WITH_AUDIO)
			if (_music != nullptr) {
				_music->SetModulePosition(order, row);
			}
#else
			static_cast<void>(order);
			static_cast<void>(row);
#endif
		} else if (musicPositionKind == 2) {
			std::int64_t frame = std::int64_t(src.ReadVariableUint64());
#if defined(WITH_AUDIO)
			if (_music != nullptr) {
				_music->SeekToFrame(frame);
			}
#else
			static_cast<void>(frame);
#endif
		}
		return true;
	}

#if defined(WITH_EDITOR)
	void LevelHandler::SuspendRendering()
	{
		_upscalePass.Detach();
		_hudUpscalePass.Detach();
	}

#	if defined(WITH_AUDIO)
	bool LevelHandler::HandOverMusic(LevelHandler& target, float lowPass)
	{
		if (_music == nullptr || _musicCurrentPath != target._musicCurrentPath) {
			return false;
		}
		target._music = Death::move(_music);
		target._musicStartDelay = 0;
		target._music->SetLowPass(lowPass);
		if (target._music->IsStopped() || target._music->IsPaused()) {
			target._music->Play();
		}
		_musicStartDelay = 0;
		return true;
	}

	std::unique_ptr<AudioStreamPlayer> LevelHandler::TakeMusic(String& path)
	{
		path = _musicCurrentPath;
		_musicStartDelay = 0;
		return Death::move(_music);
	}

	bool LevelHandler::ContinueMusic(std::unique_ptr<AudioStreamPlayer>& music, StringView path, float lowPass)
	{
		if (music == nullptr || path != _musicCurrentPath) {
			return false;
		}
		_music = Death::move(music);
		_musicStartDelay = 0;
		_music->SetLowPass(lowPass);
		if (_music->IsStopped() || _music->IsPaused()) {
			_music->Play();
		}
		return true;
	}

	void LevelHandler::SetMusicMuffling(float lowPass)
	{
		if (_music != nullptr) {
			_music->SetLowPass(lowPass);
		}
	}
#	endif

	bool LevelHandler::IsEditorPlayTest() const
	{
		return false;
	}

	void LevelHandler::ExitEditor()
	{
	}
#endif

	bool LevelHandler::CanUseLevelStateSnapshots() const
	{
		return IsLocalSession();
	}

	String LevelHandler::ResolveNextLevelName(ExitType exitType, StringView nextLevel) const
	{
		StringView realNextLevel;
		if (!nextLevel.empty()) {
			realNextLevel = nextLevel;
		} else {
			realNextLevel = ((exitType & ExitType::TypeMask) == ExitType::Bonus ? _defaultSecretLevel : _defaultNextLevel);
		}

		if (realNextLevel.empty()) {
			return {};
		}
		if (realNextLevel.contains('/')) {
			return realNextLevel;
		}
		return _levelName.partition('/')[0] + '/' + realNextLevel;
	}

	bool LevelHandler::IsReturnLevel(StringView levelName)
	{
		String nextLevel;
		if (!ContentResolver::Get().TryGetNextLevelName(levelName, nextLevel) || nextLevel.empty()) {
			return false;
		}

		// Next level without an episode refers to the same episode
		if (!nextLevel.contains('/')) {
			nextLevel = levelName.partition('/')[0] + '/' + nextLevel;
		}
		return StringUtils::equalsIgnoreCase(nextLevel, levelName);
	}

	bool LevelHandler::IsSecretExit(ExitType exitType)
	{
		ExitType exitTypeMasked = (exitType & ExitType::TypeMask);
		return (exitTypeMasked == ExitType::Special || exitTypeMasked == ExitType::Bonus);
	}

	bool LevelHandler::ReturnsFromSecretLevel(ExitType exitType) const
	{
		if (_returnLevelState == nullptr || !IsLevelStateLeftBySecretExit(*_returnLevelState)) {
			return false;
		}
		ExitType exitTypeMasked = (exitType & ExitType::TypeMask);
		return (exitTypeMasked == ExitType::Normal || exitTypeMasked == ExitType::Warp || exitTypeMasked == ExitType::Special);
	}

	void LevelHandler::CreateCheckpointSnapshot()
	{
		_checkpointSnapshotPending = false;

		if (!CanUseLevelStateSnapshots()) {
			return;
		}

		// A script keeps its state when a player dies, as in JJ2+, so it isn't in the checkpoint
		MemoryStream dest(16 * 1024);
		dest.WriteValueAsLE<float>(_waterLevel);
		dest.WriteValueAsLE<float>(_waterLevelTarget);
		dest.WriteValue<std::uint8_t>((std::uint8_t)_weatherType);
		dest.WriteValue<std::uint8_t>(_weatherIntensity);
		dest.WriteValue<std::uint8_t>(_coinsTransmuted ? 1 : 0);
		Actors::ActorStateContext context(this);
		SerializeActorsToStream(dest, true, context);
		AssignSnapshotData(_checkpointSnapshot, dest);
	}

	void LevelHandler::RestoreCheckpointSnapshot()
	{
		MemoryStream src(_checkpointSnapshot.data(), (std::int64_t)_checkpointSnapshot.size());
		_waterLevel = src.ReadValueAsLE<float>();
		_waterLevelTarget = src.ReadValueAsLE<float>();
		_weatherType = (WeatherType)src.ReadValue<std::uint8_t>();
		_weatherIntensity = src.ReadValue<std::uint8_t>();
		_coinsTransmuted = (src.ReadValue<std::uint8_t>() != 0);
		Actors::ActorStateContext context(this);
		InitializeActorsFromStream(src, context);
	}

	void LevelHandler::ApplyPendingScriptState()
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr && !_pendingScriptRestore.State.empty()) {
			_scripts->RestoreState(arrayView(_pendingScriptRestore.State.data(), _pendingScriptRestore.State.size()),
				arrayView(_pendingScriptRestore.RestoredActors.data(), _pendingScriptRestore.RestoredActors.size()));
		}
#endif
		_pendingScriptRestore = {};
	}

	void LevelHandler::SerializeActorsToStream(Stream& dest, bool forCheckpoint, Actors::ActorStateContext& context)
	{
		constexpr Actors::ActorState InstantiationFlags = Actors::ActorState::IsCreatedFromEventMap |
			Actors::ActorState::IsFromGenerator | Actors::ActorState::Illuminated | Actors::ActorState::GivesNoScore;

		SmallVector<Actors::ActorBase*, 0> serializable;
		SmallVector<Actors::ActorBase*, 0> respawnable;
		SmallVector<Actors::ActorBase*, 0> persistent;
		serializable.reserve(_actors.size());
		for (auto& actor : _actors) {
			// Players go separately, dying objects are dead already, what survives a death isn't in a checkpoint
			if (actor->GetState(Actors::ActorState::IsDestroyed) || (forCheckpoint && actor->GetState(Actors::ActorState::PreserveOnRollback)) ||
				actor->GetHealth() <= 0 || runtime_cast<Actors::Player>(actor) != nullptr) {
				continue;
			}

			bool drivenByScript = false;
#if defined(WITH_ANGELSCRIPT)
			// What a script made itself is in the state of the script, it's made again from there
			if (_scripts != nullptr && _scripts->IsKeptInScriptState(actor.get())) {
				continue;
			}
			// What a level script drives is made again by its events and the script, as JJ2+ restarts objects after a death
			drivenByScript = (actor->GetUpdateOverride() != nullptr);
#endif
			// Only an object of no event is kept by its kind
			EventType persistentType = (actor->_spawnEventType == EventType::Empty ? actor->GetPersistentType() : EventType::Empty);
			// A boss starts over after a death, so a checkpoint gets it from its event as it was before the fight
			bool restartsAfterDeath = (forCheckpoint && actor->RestartsAfterDeath());
			if (!drivenByScript && !restartsAfterDeath && actor->GetState(Actors::ActorState::Initialized) && actor->IsSerializable() && _eventSpawner.CanSpawn(actor->_spawnEventType)) {
				serializable.push_back(actor.get());
			} else if ((actor->_state & (Actors::ActorState::IsCreatedFromEventMap | Actors::ActorState::IsFromGenerator)) != Actors::ActorState::None) {
				// Objects that cannot be stored are spawned again from their events
				respawnable.push_back(actor.get());
			} else if (persistentType != EventType::Empty && actor->GetState(Actors::ActorState::Initialized) &&
				!(forCheckpoint && Actors::ActorBase::IsLeftOutOfCheckpoint(persistentType))) {
				// Objects of no event (shots, what enemies leave behind) are made again by their kind
				persistent.push_back(actor.get());
			}
		}

		// The objects refer to each other by their indices, see Actors::ActorStateArchive::Ref()
		context.AddStored(arrayView(serializable.data(), serializable.size()));
		context.AddStored(arrayView(persistent.data(), persistent.size()));

		MemoryStream actorState(1024);
		auto writeActorState = [&dest, &actorState, &context](Actors::ActorBase* actor) {
			// With its size, an object that reads back less or more can't break the objects that follow
			actorState.Seek(0, SeekOrigin::Begin);
			actorState.SetSize(0);
			Actors::ActorStateArchive ar(actorState, false, context);
			actor->OnPersistState(ar);
			dest.WriteVariableUint32((std::uint32_t)actorState.GetSize());
			dest.Write(actorState.GetBuffer(), actorState.GetSize());
		};

		dest.WriteVariableUint32((std::uint32_t)serializable.size());
		for (Actors::ActorBase* actor : serializable) {
			dest.WriteValueAsLE<std::uint16_t>((std::uint16_t)actor->_spawnEventType);
			dest.Write(actor->_spawnEventParams, sizeof(actor->_spawnEventParams));
			dest.WriteVariableInt32(actor->_spawnPos.X);
			dest.WriteVariableInt32(actor->_spawnPos.Y);
			dest.WriteVariableInt32(actor->_spawnPos.Z);
			dest.WriteVariableUint32((std::uint32_t)(actor->_state & InstantiationFlags));
			dest.WriteValueAsLE<float>(actor->_spawnFrames);
			writeActorState(actor);
		}

		dest.WriteVariableUint32((std::uint32_t)respawnable.size());
		for (Actors::ActorBase* actor : respawnable) {
			dest.WriteVariableInt32(actor->_originTile.X);
			dest.WriteVariableInt32(actor->_originTile.Y);
			dest.WriteValue<std::uint8_t>(actor->GetState(Actors::ActorState::IsFromGenerator) ? 1 : 0);
		}

		dest.WriteVariableUint32((std::uint32_t)persistent.size());
		for (Actors::ActorBase* actor : persistent) {
			std::uint8_t params[Events::EventSpawner::SpawnParamsSize] = {};
			actor->GetPersistentParams(params);
			dest.WriteValueAsLE<std::uint16_t>((std::uint16_t)actor->GetPersistentType());
			dest.Write(params, sizeof(params));
			dest.WriteVariableInt32(actor->_spawnPos.X);
			dest.WriteVariableInt32(actor->_spawnPos.Y);
			dest.WriteVariableInt32(actor->_spawnPos.Z);
			writeActorState(actor);
		}
	}

	bool LevelHandler::InitializeActorsFromStream(MemoryStream& src, Actors::ActorStateContext& context)
	{
		// Everything is read first, nothing changes if it's damaged; the states are read in place
		struct StoredActor {
			EventType Type;
			std::uint8_t Params[Events::EventSpawner::SpawnParamsSize];
			Vector3i SpawnPos;
			Actors::ActorState Flags;
			float SpawnFrames;
			const std::uint8_t* State;
			std::uint32_t StateSize;
			bool Persistent;
			bool Failed;
		};
		struct RespawnedEvent {
			Vector2i Tile;
			bool FromGenerator;
		};

		StateArchive ar(src, true);
		SmallVector<StoredActor, 0> storedActors;
		SmallVector<RespawnedEvent, 0> respawnedEvents;
		auto readStoredActor = [&ar, &src, &storedActors](bool persistent) {
			StoredActor& stored = storedActors.emplace_back();
			stored.Persistent = persistent;
			ar.ValueAsLE<std::uint16_t>(stored.Type);
			ar.Bytes(stored.Params, sizeof(stored.Params));
			ar.VariableInt32(stored.SpawnPos.X);
			ar.VariableInt32(stored.SpawnPos.Y);
			ar.VariableInt32(stored.SpawnPos.Z);
			if (!persistent) {
				ar.VariableUint32(stored.Flags);
				stored.Flags &= Actors::ActorState::InstantiationFlags;
				ar.ValueAsLE(stored.SpawnFrames);
			}
			ar.Count(stored.StateSize);
			stored.State = (ar.HasError() ? nullptr : src.GetCurrentPointer(stored.StateSize));
		};

		// The fewest bytes a stored object, an event to spawn again and an object kept by its kind take
		std::uint32_t actorCount = 0;
		ar.Count(actorCount, 27);
		storedActors.reserve(actorCount);
		for (std::uint32_t i = 0; i < actorCount && !ar.HasError(); i++) {
			readStoredActor(false);
		}
		std::uint32_t respawnCount = 0;
		ar.Count(respawnCount, 3);
		respawnedEvents.reserve(respawnCount);
		for (std::uint32_t i = 0; i < respawnCount && !ar.HasError(); i++) {
			RespawnedEvent& respawned = respawnedEvents.emplace_back();
			ar.VariableInt32(respawned.Tile.X);
			ar.VariableInt32(respawned.Tile.Y);
			ar.Bool(respawned.FromGenerator);
		}
		// A checkpoint of a saved game of an older version ends here
		std::uint32_t persistentCount = 0;
		if (ar.GetRemainingBytes() > 0) {
			ar.Count(persistentCount, 22);
		}
		storedActors.reserve(storedActors.size() + persistentCount);
		for (std::uint32_t i = 0; i < persistentCount && !ar.HasError(); i++) {
			readStoredActor(true);
		}
		if (ar.HasError()) {
			LOGE("Objects of level \"{}\" can't be restored, their state is damaged", _levelName);
			return false;
		}

		auto deactivateEvent = [this](const StoredActor& stored) {
			if ((stored.Flags & (Actors::ActorState::IsCreatedFromEventMap | Actors::ActorState::IsFromGenerator)) != Actors::ActorState::None) {
				Vector2i originTile = _eventMap->GetOriginTile(Vector2i(stored.SpawnPos.X, stored.SpawnPos.Y), stored.Type);
				if ((stored.Flags & Actors::ActorState::IsFromGenerator) == Actors::ActorState::IsFromGenerator) {
					_eventMap->ResetGenerator(originTile.X, originTile.Y);
				}
				_eventMap->Deactivate(originTile.X, originTile.Y);
			}
		};

		for (const RespawnedEvent& respawned : respawnedEvents) {
			if (respawned.FromGenerator) {
				_eventMap->ResetGenerator(respawned.Tile.X, respawned.Tile.Y);
			}
			_eventMap->Deactivate(respawned.Tile.X, respawned.Tile.Y);
		}

		// All the objects are made first, so they can refer to each other in any order; one that can't be made keeps its index
		context.ReserveRestored(storedActors.size());
		_activatingRestoredActors = true;
		for (const StoredActor& stored : storedActors) {
			std::shared_ptr<Actors::ActorBase> actor;
			if (stored.Persistent) {
				actor = Actors::ActorBase::CreatePersistentActor(stored.Type);
				if (actor != nullptr) {
					actor->OnActivated(Actors::ActorActivationDetails(this, stored.SpawnPos, stored.Params));
				} else {
					LOGW("Object of unknown kind {} isn't restored", (std::uint32_t)stored.Type);
				}
			} else {
				// The object is spawned again exactly as the first time, and only then its live state is applied
				actor = _eventSpawner.SpawnEvent(stored.Type, stored.Params, stored.Flags, stored.SpawnPos);
				if (actor != nullptr) {
					actor->_spawnFrames = stored.SpawnFrames;
				} else {
					deactivateEvent(stored);
				}
			}
			context.AddRestored(Death::move(actor));
		}
		_activatingRestoredActors = false;

		ArrayView<const std::shared_ptr<Actors::ActorBase>> restored = context.GetRestored();
		for (std::size_t i = 0; i < restored.size(); i++) {
			Actors::ActorBase* actor = restored[i].get();
			if (actor == nullptr) {
				continue;
			}
			StoredActor& stored = storedActors[i];
			MemoryStream stateSrc(stored.State, std::int64_t(stored.StateSize));
			Actors::ActorStateArchive stateAr(stateSrc, true, context);
			actor->OnPersistState(stateAr);
			if (stateAr.HasError() || stateSrc.GetPosition() != stateSrc.GetSize()) {
				LOGW("Object of event type {} (kind {}) isn't restored, it read {} of {} bytes of its state", (std::uint32_t)actor->_spawnEventType,
					(std::uint32_t)stored.Type, stateSrc.GetPosition(), stored.StateSize);
				stored.Failed = true;
				actor->_state |= Actors::ActorState::IsDestroyed;
				if (!stored.Persistent) {
					deactivateEvent(stored);
				}
			}
		}

		for (std::size_t i = 0; i < restored.size(); i++) {
			const std::shared_ptr<Actors::ActorBase>& actor = restored[i];
			if (actor == nullptr || storedActors[i].Failed) {
				continue;
			}
			AddActor(actor);

			// The events are marked as active, so the objects are not spawned for the second time
			Vector2i originTile = actor->_originTile;
			if (actor->GetState(Actors::ActorState::IsFromGenerator)) {
				_eventMap->AttachGeneratorActor(originTile.X, originTile.Y, actor);
			} else if (actor->GetState(Actors::ActorState::IsCreatedFromEventMap)) {
				_eventMap->Activate(originTile.X, originTile.Y);
			}
		}

		for (std::size_t i = 0; i < restored.size(); i++) {
			if (restored[i] != nullptr && !storedActors[i].Failed) {
				restored[i]->OnStateRestored();
			}
		}
		for (std::size_t i = 0; i < restored.size(); i++) {
			if (storedActors[i].Failed) {
				context.DropRestored(i);
			}
		}

#if defined(WITH_AUDIO)
		// A looping sound an object keeps goes on, the sounds the objects make as new ones aren't heard
		for (auto& sound : _restoringSounds) {
			if (sound->IsLooping() && sound.use_count() > 1) {
				sound->Play();
				_playingSounds.push_back(Death::move(sound));
			}
		}
		_restoringSounds.clear();
#endif
		return true;
	}

	void LevelHandler::SerializeLevelState(Stream& dest, StringView specialLevel, bool secretExit)
	{
		if (_checkpointSnapshotPending) {
			CreateCheckpointSnapshot();
		}

		dest.WriteValueAsLE<std::uint16_t>(LevelStateVersion);
		WriteSnapshotString(dest, _levelName);
		dest.WriteValue<std::uint8_t>((std::uint8_t)_difficulty);
		std::uint8_t flags = 0;
		if (_isReforged) flags |= 0x01;
		if (_cheatsUsed) flags |= 0x02;
		if (_checkpointCreated) flags |= 0x04;
		if (secretExit) flags |= LevelStateLeftBySecretExit;
		if (_coinsTransmuted) flags |= LevelStateCoinsTransmuted;
		dest.WriteValue<std::uint8_t>(flags);
		dest.WriteValueAsLE<float>(_elapsedFrames);
		dest.WriteValueAsLE<float>(_checkpointFrames);
		dest.WriteValueAsLE<float>(_waterLevel);
		dest.WriteValueAsLE<float>(_waterLevelTarget);
		dest.WriteValue<std::uint8_t>((std::uint8_t)_weatherType);
		dest.WriteValue<std::uint8_t>(_weatherIntensity);
		WriteSnapshotString(dest, _musicDefaultPath);
		WriteSnapshotString(dest, _musicCurrentPath);
		dest.WriteVariableInt32(_levelBounds.X);
		dest.WriteVariableInt32(_levelBounds.W);

		_tileMap->SerializeSnapshotToStream(dest);
		_eventMap->SerializeSnapshotToStream(dest);

		Actors::ActorStateContext context(this);
		dest.WriteValue<std::uint8_t>((std::uint8_t)_players.size());
		for (Actors::Player* player : _players) {
			dest.WriteValue<std::uint8_t>(player->GetPlayerIndex());
			dest.WriteValue<std::uint8_t>((std::uint8_t)player->GetPersistentPlayerType());
			MemoryStream playerState(512);
			Actors::ActorStateArchive ar(playerState, false, context);
			static_cast<Actors::ActorBase*>(player)->OnPersistState(ar);
			dest.WriteVariableUint32((std::uint32_t)playerState.GetSize());
			dest.Write(playerState.GetBuffer(), playerState.GetSize());
		}

		SerializeActorsToStream(dest, false, context);

		WriteSnapshotData(dest, &_checkpointSnapshot);
		// A special level can lead to another special level, then both of them have to be returned from
		WriteSnapshotData(dest, _returnLevelState.get());

		// The special level the state is left to is stored as completed already, because the state is restored only
		// once it's completed (see PrepareNextLevelInitialization()); a saved game leaves to none
		dest.WriteVariableUint32((std::uint32_t)_completedSpecialLevels.size() + (specialLevel.empty() ? 0 : 1));
		for (const String& level : _completedSpecialLevels) {
			WriteSnapshotString(dest, level);
		}
		if (!specialLevel.empty()) {
			WriteSnapshotString(dest, specialLevel);
		}

		// The script as it is now, it refers to the stored objects by their indices; written in place, its size afterwards
		std::int64_t scriptStateSizePosition = dest.GetPosition();
		dest.WriteValueAsLE<std::uint32_t>(0);
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			_scripts->SerializeState(dest, context);
		}
#endif
		std::int64_t scriptStateEnd = dest.GetPosition();
		dest.Seek(scriptStateSizePosition, SeekOrigin::Begin);
		dest.WriteValueAsLE<std::uint32_t>((std::uint32_t)(scriptStateEnd - scriptStateSizePosition - (std::int64_t)sizeof(std::uint32_t)));
		dest.Seek(scriptStateEnd, SeekOrigin::Begin);
	}

	bool LevelHandler::InitializeFromLevelState(const LevelStateSnapshot& state, const LevelInitialization& levelInit)
	{
		ZoneScopedC(0x4876AF);

		MemoryStream src(state.data(), (std::int64_t)state.size());
		std::uint16_t version = src.ReadValueAsLE<std::uint16_t>();
		if (!IsLevelStateVersionSupported(version)) {
			LOGE("Level state has unsupported version {}", version);
			return false;
		}

		_levelName = ReadSnapshotString(src);
		_difficulty = (GameDifficulty)src.ReadValue<std::uint8_t>();
		std::uint8_t flags = src.ReadValue<std::uint8_t>();
		// Cheats could have been used also in the special level
		_isReforged = levelInit.IsReforged;
		_cheatsUsed = (levelInit.CheatsUsed || (flags & 0x02) != 0);
		_checkpointCreated = ((flags & 0x04) != 0);
		_coinsTransmuted = ((flags & LevelStateCoinsTransmuted) != 0);
		float elapsedFrames = src.ReadValueAsLE<float>();
		_checkpointFrames = src.ReadValueAsLE<float>();
		float waterLevel = src.ReadValueAsLE<float>();
		float waterLevelTarget = src.ReadValueAsLE<float>();
		WeatherType weatherType = (WeatherType)src.ReadValue<std::uint8_t>();
		std::uint8_t weatherIntensity = src.ReadValue<std::uint8_t>();
		String musicDefaultPath = ReadSnapshotString(src);
		String musicCurrentPath = ReadSnapshotString(src);
		std::int32_t levelBoundsLeft = src.ReadVariableInt32();
		std::int32_t levelBoundsWidth = src.ReadVariableInt32();

		// The time spent in the special level counts too
		std::uint64_t elapsedMilliseconds = (std::uint64_t)(elapsedFrames * FrameTimer::SecondsPerFrame * 1000.0f);
		_elapsedMillisecondsBegin = (levelInit.ElapsedMilliseconds > elapsedMilliseconds ? levelInit.ElapsedMilliseconds - elapsedMilliseconds : 0);

		auto& resolver = ContentResolver::Get();
		// Scoped, because it returns early when the level cannot be loaded - see LoadingScope
		ContentResolver::LoadingScope loadingScope(resolver);

#if defined(RHI_CAP_POSTPROCESSING)
		_noiseTexture = resolver.GetNoiseTexture();
#endif

		_rootNode = CreateRootNode();
		_rootNode->SetVisitOrderState(SceneNode::VisitOrderState::Disabled);

		_console = std::make_unique<UI::InGameConsole>(this);

		LevelDescriptor descriptor;
		if (!LoadLevel(descriptor)) {
			LOGE("Cannot load level \"{}\"", _levelName);
			// The previous level can still be running and it isn't asked for its resources
			loadingScope.Cancel();
			return false;
		}

		// TRANSLATORS: Debug message in the console when a level is restored from a saved state, {} is level name
		_console->WriteLine(UI::MessageLevel::Debug, _f("Level \"{}\" restored", descriptor.DisplayName));

		// The music that was playing when the level was left is started instead of the default one
		descriptor.MusicPath = musicCurrentPath;
		AttachComponents(Death::move(descriptor));
		_musicDefaultPath = Death::move(musicDefaultPath);
		_waterLevel = waterLevel;
		_waterLevelTarget = waterLevelTarget;
		_weatherType = weatherType;
		_weatherIntensity = weatherIntensity;

		if (!_tileMap->InitializeSnapshotFromStream(src) || !_eventMap->InitializeSnapshotFromStream(src)) {
			LOGE("Cannot restore level \"{}\"", _levelName);
			return false;
		}

		Actors::ActorStateContext context(this);
		LevelStateSnapshot playerState;
		std::uint32_t playerCount = src.ReadValue<std::uint8_t>();
		if (playerCount > (std::uint32_t)ControlScheme::MaxSupportedPlayers) {
			LOGE("Cannot restore level \"{}\", the state is damaged", _levelName);
			return false;
		}
		_players.reserve(playerCount);
		for (std::uint32_t i = 0; i < playerCount; i++) {
			std::uint8_t playerIndex = src.ReadValue<std::uint8_t>();
			PlayerType playerType = (PlayerType)src.ReadValue<std::uint8_t>();
			if (playerIndex >= ControlScheme::MaxSupportedPlayers || playerType < PlayerType::Jazz || playerType > PlayerType::Bird2 ||
				!ReadSnapshotData(src, playerState)) {
				LOGE("Cannot restore level \"{}\", the state is damaged", _levelName);
				return false;
			}

			std::shared_ptr<Actors::Player> player = CreateResumablePlayer((std::int32_t)i);
			Actors::Player* ptr = player.get();

			std::uint8_t playerParams[2] = { (std::uint8_t)playerType, playerIndex };
			player->OnActivated(Actors::ActorActivationDetails(this, Vector3i(0, 0, PlayerZ - playerIndex), playerParams));

			// The viewport first, so the ambient light the state restores reaches it (see SetAmbientLight())
			AssignViewport(ptr);
			MemoryStream playerStateStream(playerState.data(), (std::int64_t)playerState.size());
			Actors::ActorStateArchive ar(playerStateStream, true, context);
			static_cast<Actors::ActorBase*>(ptr)->OnPersistState(ar);

			_players.push_back(ptr);
			AddActor(player);

			if (ar.HasError() || playerStateStream.GetPosition() != playerStateStream.GetSize()) {
				LOGE("Cannot restore level \"{}\", the state of a player is damaged", _levelName);
				return false;
			}

			// Apply the progress made in the special level, the player appears on the spot the level was left from
			if (i < (std::uint32_t)LevelInitialization::MaxPlayerCount && levelInit.PlayerCarryOvers[i].Type != PlayerType::None) {
				ExitType exitType = ExitType::Warp | (levelInit.LastExitType & ExitType::FastTransition);
				ptr->ReceiveReturnCarryOver(exitType, levelInit.PlayerCarryOvers[i]);
			}
		}

		_hud = CreateHUD();
		_hud->BeginFadeIn((levelInit.LastExitType & ExitType::FastTransition) == ExitType::FastTransition);

		// Set it after the players are restored, so ambient light transition is skipped, but before the objects,
		// because some of them derive their phase from the elapsed time when they're spawned
		_elapsedFrames = elapsedFrames;

		LevelStateSnapshot returnLevelState;
		if (!InitializeActorsFromStream(src, context) || !ReadSnapshotData(src, _checkpointSnapshot) || !ReadSnapshotData(src, returnLevelState)) {
			LOGE("Cannot restore level \"{}\", the state is damaged", _levelName);
			return false;
		}
		if (!returnLevelState.empty()) {
			_returnLevelState = std::make_shared<LevelStateSnapshot>(Death::move(returnLevelState));
		}

		ReadSnapshotStrings(src, _completedSpecialLevels);
		_pendingScriptRestore = {};
		std::uint32_t scriptStateSize = (GetRemainingBytes(src) >= (std::int64_t)sizeof(std::uint32_t) ? src.ReadValueAsLE<std::uint32_t>() : 0);
		if (scriptStateSize > 0 && (std::int64_t)scriptStateSize <= GetRemainingBytes(src)) {
			_pendingScriptRestore.State.resize_for_overwrite(scriptStateSize);
			src.Read(_pendingScriptRestore.State.data(), scriptStateSize);
			auto restored = context.GetRestored();
			_pendingScriptRestore.RestoredActors.reserve(restored.size());
			for (const auto& actor : restored) {
				_pendingScriptRestore.RestoredActors.push_back(actor);
			}
		}

		if (!_players.empty() && (levelBoundsLeft != _levelBounds.X || levelBoundsWidth != _levelBounds.W)) {
			LimitCameraView(_players[0], _players[0]->GetPos(), levelBoundsLeft, levelBoundsWidth);
		}
		for (Actors::Player* player : _players) {
			WarpCameraToTarget(player, true);
		}

		resolver.PreloadDeferredAnimations();

		OnInitialized();

		// The level was left after it began, onLevelBegin() won't run again, see ProcessEvents()
		if (_checkpointCreated) {
			ApplyPendingScriptState();
#if defined(WITH_ANGELSCRIPT)
			if (_scripts != nullptr) {
				_scripts->OnLevelResumed();
			}
#endif
		}

		for (Actors::ActorBase* player : _players) {
			if (player->_health <= 0 && player->_renderer.IsDrawEnabled()) {
				// Saved while it was dying, the death starts again, because only its end respawns the player
				player->OnPerish(nullptr);
			}
		}

		return true;
	}

	void LevelHandler::OnTileFrozen(std::int32_t x, std::int32_t y)
	{
		bool iceBlockFound = false;
		FindCollisionActorsByAABB(nullptr, AABBf(x - 1.0f, y - 1.0f, x + 1.0f, y + 1.0f), [&iceBlockFound](Actors::ActorBase* actor) -> bool {
			if ((actor->GetState() & Actors::ActorState::IsDestroyed) != Actors::ActorState::None) {
				return true;
			}

			auto* iceBlock = runtime_cast<Actors::Environment::IceBlock>(actor);
			if (iceBlock != nullptr) {
				iceBlock->ResetTimeLeft();
				iceBlockFound = true;
				return false;
			}

			return true;
		});

		if (!iceBlockFound) {
			std::shared_ptr<Actors::Environment::IceBlock> iceBlock = std::make_shared<Actors::Environment::IceBlock>();
			iceBlock->OnActivated(Actors::ActorActivationDetails(
				this,
				Vector3i(x - 1, y - 2, ILevelHandler::MainPlaneZ)
			));
			AddActor(iceBlock);
		}
	}

	Actors::Player* LevelHandler::GetPlayerOfView(const Viewport* view) const
	{
		for (const auto& viewport : _assignedViewports) {
			if (viewport->_view.get() == view) {
				return runtime_cast<Actors::Player>(viewport->_targetActor);
			}
		}
		return nullptr;
	}

#if defined(TILEMAP_LAYER_EFFECTS)
	Tiles::LayerEffectsTarget* LevelHandler::GetLayerEffectsTarget(const Viewport* view)
	{
		for (auto& viewport : _assignedViewports) {
			if (viewport->_view.get() == view) {
				return viewport->GetLayerEffectsTarget();
			}
		}
		return nullptr;
	}

	void LevelHandler::OnLayerEffectsChanged()
	{
		// The passes the special layers need are allocated with the viewports, so they are set up again
		if (!_assignedViewports.empty()) {
			CommitViewports();
		}
	}
#endif

	void LevelHandler::BeforeActorDestroyed(Actors::ActorBase* actor)
	{
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			_scripts->OnActorDestroyed(actor);
		}
#endif
	}

	void LevelHandler::ProcessEvents(float timeMult)
	{
		ZoneScopedC(0x4876AF);

		if (!_players.empty()) {
			// A larger view grows the range by half of its excess on each side, so the margin past its edge stays the same
			constexpr std::int32_t TwoTiles = TileSet::DefaultTileSize * 2;
			Vector2i maxViewSize = GetMaxWorldViewSize();
			std::int32_t rangeX = ActivateTileRange + (std::max<std::int32_t>(maxViewSize.X - DefaultWidth, 0) + TwoTiles - 1) / TwoTiles;
			std::int32_t rangeY = ActivateTileRange + (std::max<std::int32_t>(maxViewSize.Y - DefaultHeight, 0) + TwoTiles - 1) / TwoTiles;

			std::size_t playerCount = _players.size();
			SmallVector<AABBi, ControlScheme::MaxSupportedPlayers * 2> playerZones;
			playerZones.reserve(playerCount * 2);
			for (std::size_t i = 0; i < playerCount; i++) {
				auto pos = _players[i]->GetPos();
				std::int32_t tx = (std::int32_t)pos.X / TileSet::DefaultTileSize;
				std::int32_t ty = (std::int32_t)pos.Y / TileSet::DefaultTileSize;

				const auto& activationRange = playerZones.emplace_back(tx - rangeX, ty - rangeY, tx + rangeX, ty + rangeY);
				playerZones.emplace_back(activationRange.L - 4, activationRange.T - 4, activationRange.R + 4, activationRange.B + 4);
			}

			// Deactivation asks where an actor started, never where it is, so one that has wandered from its
			// origin could be destroyed in plain sight. The camera leads the player and stops at the level
			// bounds, so the visible world is taken from it rather than inferred from the player. Headless is
			// skipped because a viewport assigned there is never initialized and would have no render target.
			SmallVector<AABBf, ControlScheme::MaxSupportedPlayers> visibleRects;
			// What is out of these can be updated only in part, see Actors::ActorBase::OnUpdateOutOfView()
			SmallVector<AABBf, ControlScheme::MaxSupportedPlayers> nearRects;
			if (!ContentResolver::Get().IsHeadless()) {
				for (auto& viewport : _assignedViewports) {
					if (!viewport->IsShown()) {
						// The same as another one
						continue;
					}
					// `AABB` is the hitbox, which a sprite can overhang, so the rectangle is grown by a tile. That
					// is still far inside the margin the activation box itself keeps beyond the edge of the view.
					const Rectf visibleArea = viewport->GetVisibleArea();
					const Vector2f halfView = visibleArea.GetSize() * 0.5f;
					const float slack = (float)TileSet::DefaultTileSize;
					const Vector2f center = visibleArea.Center();
					visibleRects.emplace_back(center.X - halfView.X - slack, center.Y - halfView.Y - slack,
						center.X + halfView.X + slack, center.Y + halfView.Y + slack);

					if constexpr (Actors::ActorBase::SkipsUpdatesOutOfView) {
						// Enough for the sprite, for the lights around it and for how far the camera moves in this frame
						const float margin = (float)TileSet::DefaultTileSize * 3;
						nearRects.emplace_back(center.X - halfView.X - margin, center.Y - halfView.Y - margin,
							center.X + halfView.X + margin, center.Y + halfView.Y + margin);
					}
				}
			}

			for (auto& actor : _actors) {
				if constexpr (Actors::ActorBase::SkipsUpdatesOutOfView) {
					bool isOutOfView = !nearRects.empty();
					for (const AABBf& nearRect : nearRects) {
						if (nearRect.Contains(actor->_pos)) {
							isOutOfView = false;
							break;
						}
					}
					actor->_isOutOfView = isOutOfView;
				}

				if ((actor->_state & (Actors::ActorState::IsCreatedFromEventMap | Actors::ActorState::IsFromGenerator)) != Actors::ActorState::None) {
					// Where it was spawned, the origin tile of an off-grid event lies past the bottom of the level
					Vector2i spawnTile(actor->_spawnPos.X / TileSet::DefaultTileSize, actor->_spawnPos.Y / TileSet::DefaultTileSize);
					bool isInside = false;
					for (std::size_t i = 1; i < playerZones.size(); i += 2) {
						if (playerZones[i].Contains(spawnTile)) {
							isInside = true;
							break;
						}
					}

					if (!isInside) {
						for (const AABBf& visibleRect : visibleRects) {
							if (visibleRect.Overlaps(actor->AABB)) {
								isInside = true;
								break;
							}
						}
					}

					bool deactivates = !isInside;
#if defined(WITH_ANGELSCRIPT)
					if (deactivates && actor->GetUpdateOverride() != nullptr) {
						deactivates = actor->GetUpdateOverride()->OnTileDeactivated(actor.get());
					}
#endif
					if (deactivates && actor->OnTileDeactivated()) {
						Vector2i originTile = actor->_originTile;
						if ((actor->_state & Actors::ActorState::IsFromGenerator) == Actors::ActorState::IsFromGenerator) {
							_eventMap->ResetGenerator(originTile.X, originTile.Y);
						}

						_eventMap->Deactivate(originTile.X, originTile.Y);
						actor->_state |= Actors::ActorState::IsDestroyed;
					}
				}
			}

			// Searching a whole zone (53x53 tiles) every frame almost never finds anything. A zone is searched whole
			// only when it's new or an event in it changed (see EventMap::TakeActivationChanges()), otherwise only
			// the rows and columns it moved into.
			AABBi changedTiles;
			const bool hasChangedTiles = _eventMap->TakeActivationChanges(changedTiles);
			for (std::size_t i = 0; i < playerZones.size(); i += 2) {
				const auto& activationZone = playerZones[i];
				const std::size_t zoneIndex = i / 2;
				if (zoneIndex < _activatedZones.size() && !(hasChangedTiles && changedTiles.Overlaps(activationZone))) {
					const AABBi previousZone = _activatedZones[zoneIndex];
					if (previousZone.Overlaps(activationZone)) {
						if (activationZone.L < previousZone.L) {
							_eventMap->ActivateEvents(activationZone.L, activationZone.T, previousZone.L - 1, activationZone.B, true);
						}
						if (activationZone.R > previousZone.R) {
							_eventMap->ActivateEvents(previousZone.R + 1, activationZone.T, activationZone.R, activationZone.B, true);
						}
						const std::int32_t left = std::max(activationZone.L, previousZone.L);
						const std::int32_t right = std::min(activationZone.R, previousZone.R);
						if (activationZone.T < previousZone.T) {
							_eventMap->ActivateEvents(left, activationZone.T, right, previousZone.T - 1, true);
						}
						if (activationZone.B > previousZone.B) {
							_eventMap->ActivateEvents(left, previousZone.B + 1, right, activationZone.B, true);
						}
						_activatedZones[zoneIndex] = activationZone;
						continue;
					}
				}

				_eventMap->ActivateEvents(activationZone.L, activationZone.T, activationZone.R, activationZone.B, true);
				if (zoneIndex >= _activatedZones.size()) {
					_activatedZones.resize(zoneIndex + 1);
				}
				_activatedZones[zoneIndex] = activationZone;
			}
			_activatedZones.resize(playerZones.size() / 2);

			if (!_checkpointCreated) {
				// Create checkpoint after first call to ActivateEvents() to avoid duplication of objects that are spawned near player spawn
				_checkpointCreated = true;
				_eventMap->CreateCheckpointForRollback();
				_tileMap->CreateCheckpointForRollback();
#if defined(WITH_ANGELSCRIPT)
				if (_scripts != nullptr) {
					_scripts->OnCheckpointCreated();
					_scripts->OnLevelBegin();
				}
#endif
				// A resumed game gets the state of its script once the script began, before it runs for the first time
				ApplyPendingScriptState();
				CreateCheckpointSnapshot();
			}
		}

		_eventMap->ProcessGenerators(timeMult);
	}

	void LevelHandler::ProcessQueuedNextLevel()
	{
		bool playersReady = true;
		for (auto player : _players) {
			// Exit type was already provided in BeginLevelChange()
			playersReady &= player->OnLevelChanging(nullptr, ExitType::None);
		}

		if (playersReady && _nextLevelTime <= 0.0f) {
			LevelInitialization levelInit;
			PrepareNextLevelInitialization(levelInit);
			HandleLevelChange(Death::move(levelInit));
		}
	}

	void LevelHandler::PrepareNextLevelInitialization(LevelInitialization& levelInit)
	{
		String nextLevel = ResolveNextLevelName(_nextLevelType, _nextLevelName);
		if (_returnLevelState != nullptr && (ReturnsFromSecretLevel(_nextLevelType) || StringUtils::equalsIgnoreCase(nextLevel, _levelName))) {
			// The special level is completed, so return back to the level it was entered from
			levelInit.LevelName = ReadLevelStateName(*_returnLevelState);
			levelInit.RestoreLevelState = _returnLevelState;
		} else {
			levelInit.LevelName = Death::move(nextLevel);
			levelInit.ReturnLevelState = _leftLevelState;
		}

		auto p = _levelName.partition('/');

		levelInit.Difficulty = _difficulty;
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr) {
			levelInit.Difficulty = _scripts->GetNextLevelDifficulty(_difficulty);
		}
#endif
		levelInit.IsReforged = _isReforged;
		levelInit.CheatsUsed = _cheatsUsed;
		levelInit.LastExitType = _nextLevelType;
		levelInit.LastEpisodeName = p[0];
		levelInit.ElapsedMilliseconds = _elapsedMillisecondsBegin + (std::uint64_t)(_elapsedFrames * FrameTimer::SecondsPerFrame * 1000.0f);

		std::int32_t playerCount = (std::int32_t)std::min(_players.size(), arraySize(levelInit.PlayerCarryOvers));
		for (std::int32_t i = 0; i < playerCount; i++) {
			levelInit.PlayerCarryOvers[i] = _players[i]->PrepareLevelCarryOver();
		}
	}

	Recti LevelHandler::GetPlayerViewportBounds(const Recti& area, std::int32_t index)
	{
		std::int32_t count = (std::int32_t)_assignedViewports.size();
		std::int32_t w = area.W;
		std::int32_t h = area.H;

		switch (count) {
			default:
			case 1: {
				return area;
			}
			case 2: {
				if (PreferencesCache::PreferVerticalSplitscreen) {
					std::int32_t halfW = w / 2;
					return Recti(area.X + index * halfW, area.Y, halfW, h);
				} else {
					std::int32_t halfH = h / 2;
					return Recti(area.X, area.Y + index * halfH, w, halfH);
				}
			}
			case 3:
			case 4: {
				std::int32_t halfW = (w + 1) / 2;
				std::int32_t halfH = (h + 1) / 2;
				return Recti(area.X + (index % 2) * halfW, area.Y + (index / 2) * halfH, halfW, halfH);
			}
		}
	}

	void LevelHandler::UpdateWaterLevel(float ticks)
	{
		// Measured in the original: 8 px up and down in 1024 ticks, followed only once it's more than a step away
		constexpr float BobHeight = 8.0f;
		constexpr float BobPeriodTicks = 1024.0f;
		constexpr float NoLegacyWater = 32767.0f;

		// The water never comes to a level without any, unless it's put there at once
		if (_waterLevel == NoLegacyWater || _waterLevel >= (float)UINT16_MAX) {
			return;
		}

		float phase = std::fmod(_elapsedFrames * (70.0f / 60.0f), BobPeriodTicks) * (fTwoPi / BobPeriodTicks);
		float diff = _waterLevelTarget + sinf(phase) * BobHeight - _waterLevel;
		if (std::abs(diff) > _waterChangeSpeed) {
			_waterLevel += std::copysign(std::min<float>(_waterChangeSpeed * ticks, std::abs(diff)), diff);
		}
	}

	void LevelHandler::ProcessWeather(float timeMult)
	{
		// Weather is by far the busiest particle producer (it respawns every frame), so the particle quality
		// preference reaches it too: none of it when particles are off, half the density at the low quality.
		// A headless server has no viewport to spawn the debris around and loads no textures to size it by,
		// so none of the work below applies there - and the weather type turns non-empty as soon as the first
		// player activates an `AreaWeather` tile.
		if (!IsWeatherActive(_weatherType) || PreferencesCache::Particles == ParticleQuality::Off ||
			ContentResolver::Get().IsHeadless()) {
			return;
		}
#if defined(WITH_ANGELSCRIPT)
		if (_scripts != nullptr && _scripts->OwnsWeather()) {
			// Particles of the scripts instead
			return;
		}
#endif

		std::size_t playerCount = _assignedViewports.size();
		SmallVector<Rectf, ControlScheme::MaxSupportedPlayers> playerZones;
		playerZones.reserve(playerCount);
		for (std::size_t i = 0; i < playerCount; i++) {
			auto& viewport = _assignedViewports[i];
			if (!viewport->IsShown()) {
				continue;
			}
			Rectf cullingRect = (viewport->IsInCell() ? viewport->GetVisibleArea() : viewport->_view->GetCullingRect());
			if (!viewport->IsFreeCamera() && viewport->GetCameraScale() > 1.0f) {
				// Where the view ends up after it eased to its own size, so the weather is already there
				Vector2f center = cullingRect.Center();
				Vector2f size = viewport->GetViewportSize().As<float>();
				cullingRect = Rectf(center.X - size.X * 0.5f, center.Y - size.Y * 0.5f, size.X, size.Y);
			}

			bool found = false;
			for (std::size_t j = 0; j < playerZones.size(); j++) {
				if (playerZones[j].Overlaps(cullingRect)) {
					playerZones[j].Union(cullingRect);
					found = true;
					break;
				}
			}

			if (!found) {
				playerZones.push_back(Death::move(cullingRect));
			}
		}

		// The intensity of JJ2+ shows as many particles in the view as 3 per frame of it here (compared with JJ2+)
		constexpr float IntensityScale = 3.0f;
		float effectiveIntensity = IntensityScale * (PreferencesCache::Particles == ParticleQuality::Low ? _weatherIntensity * 0.5f : (float)_weatherIntensity);
		std::int32_t weatherIntensity = std::max<std::int32_t>((std::int32_t)(effectiveIntensity * timeMult), 1);

		bool isRain = (GetWeatherKind(_weatherType) == WeatherType::Rain);
		auto* res = _commonResources->FindAnimation(isRain ? Rain : Snow);
		if (res == nullptr) {
			return;
		}

		auto& resBase = res->Base;
		Vector2i texSize = resBase->TextureDiffuse->GetSize();
		// The weather sprite is loaded indexed now, so the debris must recolor through its palette offset (-1 = baked)
		std::int32_t paletteOffset = (((resBase->Flags & GenericGraphicResourceFlags::Indexed) == GenericGraphicResourceFlags::Indexed) ? (std::int32_t)res->PaletteOffset : -1);

		for (auto& zone : playerZones) {
			for (std::int32_t i = 0; i < weatherIntensity; i++) {
				// Weather respawns every frame while its particles live for about three seconds, so it settles at
				// a few hundred live particles - on the consoles that is the whole debris budget, and a death
				// burst (the effect that actually matters) would find nothing left. Give it its own smaller share.
				if (TileMap::MaxWeatherDebrisCount > 0 && _tileMap->GetDebrisCount() >= TileMap::MaxWeatherDebrisCount) {
					return;
				}

				TileMap::DebrisFlags debrisFlags;
				if ((_weatherType & WeatherType::OutdoorsOnly) == WeatherType::OutdoorsOnly) {
					debrisFlags = TileMap::DebrisFlags::Disappear;
				} else {
					debrisFlags = (Random().FastFloat() > 0.7f
						? TileMap::DebrisFlags::None
						: TileMap::DebrisFlags::Disappear);
				}

				// Where it crosses the view in its life, snow drifts left and rain right
				Vector2f debrisPos = Vector2f(zone.X + (isRain ? Random().FastFloat(zone.W * -0.5f, zone.W * 1.25f) : Random().FastFloat(zone.W * -0.25f, zone.W * 1.5f)),
					zone.Y + Random().NextFloat(zone.H * -0.6f, zone.H));

				float scale = Random().FastFloat(0.4f, 1.1f);

				std::uint32_t curAnimFrame = res->FrameOffset + Random().Next(0, res->FrameCount);
				Recti frameRect = resBase->GetFrameRect(curAnimFrame);
				Vector2i frameOffset = resBase->GetFrameOffset(curAnimFrame);

				TileMap::DestructibleDebris debris = { };
				debris.Pos = debrisPos;
				// The depth follows the size, in the steps the particles of the weather are batched by (see TileMap::WeatherDepthStep)
				debris.Depth = MainPlaneZ - 100 + (std::uint16_t)((std::int32_t)(200 * scale) / TileMap::WeatherDepthStep * TileMap::WeatherDepthStep);
				// Sized by the frame's own area rather than the logical cell: with trimmed frames the two
				// differ per frame, and stretching a trimmed frame over the whole cell visibly distorts it
				debris.Size = Vector2f((float)frameRect.W, (float)frameRect.H);
				debris.FrameOffset = Vector2f(frameOffset.X + (frameRect.W - resBase->FrameDimensions.X) * 0.5f,
					frameOffset.Y + (frameRect.H - resBase->FrameDimensions.Y) * 0.5f);

				if (isRain) {
					float speedX = Random().FastFloat(2.2f, 2.7f) * scale;
					float speedY = Random().FastFloat(7.6f, 8.6f) * scale;
					debris.Speed = Vector2f(speedX, speedY);
					debris.Acceleration = Vector2f(0.0f, 0.0f);
					debris.Angle = atan2Approx(speedY, speedX);
					debris.AngleSpeed = 0.0f;
				} else {
					float speedX = Random().FastFloat(-1.6f, -1.2f) * scale;
					float speedY = Random().FastFloat(3.0f, 4.0f) * scale;
					float accel = Random().FastFloat(-0.008f, 0.008f) * scale;
					debris.Speed = Vector2f(speedX, speedY);
					debris.Acceleration = Vector2f(accel, -std::abs(accel));
					if constexpr (TileMap::WeatherDebrisSpins) {
						debris.Angle = Random().FastFloat(0.0f, fTwoPi);
						debris.AngleSpeed = speedX * 0.02f;
					} else {
						debris.Angle = 0.0f;
						debris.AngleSpeed = 0.0f;
					}
				}

				debris.Scale = scale;
				debris.ScaleSpeed = 0.0f;
				debris.Alpha = 1.0f;
				debris.AlphaSpeed = 0.0f;

				debris.Time = 180.0f;

				debris.TexScaleX = (float(frameRect.W) / float(texSize.X));
				debris.TexBiasX = (float(frameRect.X) / float(texSize.X));
				debris.TexScaleY = (float(frameRect.H) / float(texSize.Y));
				debris.TexBiasY = (float(frameRect.Y) / float(texSize.Y));

				debris.DiffuseTexture = resBase->TextureDiffuse.get();
				debris.PaletteOffset = paletteOffset;
				debris.Flags = debrisFlags;

				_tileMap->CreateDebris(debris);
			}
		}
	}

	void LevelHandler::ResolveCollisions(float timeMult, bool updateRenderers)
	{
		ZoneScopedC(0x4876AF);

		auto it = _actors.begin();
		while (it != _actors.end()) {
			Actors::ActorBase* actor = it->get();
			if (updateRenderers && !actor->IsAsleep()) {
				actor->UpdateRendererPosition();
			}
			if (actor->GetState(Actors::ActorState::IsDestroyed)) {
				BeforeActorDestroyed(actor);
				if (actor == _activeBoss.get()) {
					// It's held until the level ends, but it must not go on fighting (a mounted copter is kept by its rider instead)
					actor->SetParent(nullptr);
				}
				if (actor->_collisionProxyID != Collisions::NullNode) {
					_collisions.DestroyProxy(actor->_collisionProxyID);
					actor->_collisionProxyID = Collisions::NullNode;
				}
				it = _actors.eraseUnordered(it);
				continue;
			}
			
			if (actor->GetState(Actors::ActorState::IsDirty) && actor->_collisionProxyID != Collisions::NullNode) {
				actor->UpdateAABB();

				// The proxy has to cover the path the actor took, not just where it ended up. The tree only
				// extends a proxy *forwards* (it predicts the next step from the speed), so a small object the
				// actor passed over during this frame ends up behind the proxy and the pair is never reported
				// to UpdatePairs() at all - no amount of testing in OnPairAdded() can recover it then. Stretching
				// the box back over the path only widens the candidate set; both the pair handler and
				// FindCollisionActorsByAABB() still decide with a precise test. A warp or any other forced
				// relocation is not a path and resets it (see Actors::ActorBase::ResetPathTracking()), so the
				// box stays as small as the actor's own movement.
				AABBf sweptAABB = actor->AABB;
				Vector2f delta = actor->_pos - actor->_frameStartPos;
				if (delta.X > 0.0f) {
					sweptAABB.L -= delta.X;
				} else {
					sweptAABB.R -= delta.X;
				}
				if (delta.Y > 0.0f) {
					sweptAABB.T -= delta.Y;
				} else {
					sweptAABB.B -= delta.Y;
				}

				_collisions.MoveProxy(actor->_collisionProxyID, sweptAABB, actor->_speed * timeMult);
				actor->SetState(Actors::ActorState::IsDirty, false);
			}
			++it;
		}

		struct UpdatePairsHelper {
			void OnPairAdded(void* proxyA, void* proxyB) {
				Actors::ActorBase* actorA = (Actors::ActorBase*)proxyA;
				Actors::ActorBase* actorB = (Actors::ActorBase*)proxyB;
				if (((actorA->GetState() | actorB->GetState()) & (Actors::ActorState::CollideWithOtherActors | Actors::ActorState::IsDestroyed)) != Actors::ActorState::CollideWithOtherActors) {
					return;
				}
				// One of them is enough, but the body of a player touches nothing
				if (IsBodyOfPlayer(actorA) || IsBodyOfPlayer(actorB)) {
					return;
				}

				// The swept tests catch the pair that a fast object skipped over between two frames, which
				// the plain overlap test at the end positions cannot see (a spring or another small object
				// is easy to jump clean over at a low frame rate)
				if (actorA->IsCollidingWith(actorB) || actorA->HasCrossedOver(actorB) || actorB->HasCrossedOver(actorA)) {
#if defined(WITH_ANGELSCRIPT)
					// An object a level script drives may handle the collision itself
					if (Actors::ActorBase::HandleCollisionByOverride(actorA, actorB)) {
						return;
					}
#endif
					if (!actorA->OnHandleCollision(actorB)) {
						actorB->OnHandleCollision(actorA);
					}
				}
			}

			static bool IsBodyOfPlayer(Actors::ActorBase* actor) {
				return (!actor->GetState(Actors::ActorState::CollideWithOtherActors) && runtime_cast<Actors::Player>(actor) != nullptr);
			}
		};
		UpdatePairsHelper helper;
		_collisions.UpdatePairs(&helper);
	}

	void LevelHandler::AssignViewport(Actors::Player* player)
	{
		_assignedViewports.push_back(std::make_unique<Rendering::PlayerViewport>(this, player));

#if defined(WITH_AUDIO)
		for (auto& current : _playingSounds) {
			if (auto* currentForSplitscreen = runtime_cast<AudioBufferPlayerForSplitscreen>(current.get())) {
				currentForSplitscreen->UpdateViewports(_assignedViewports);
			}
		}
#endif
	}

	void LevelHandler::UnassignViewport(Actors::Player* player)
	{
		bool success = false;
		for (std::size_t i = 0; i < _assignedViewports.size(); i++) {
			if (_assignedViewports[i]->_targetActor == player) {
				_assignedViewports.eraseUnordered(i);
				success = true;
				break;
			}
		}
		
#if defined(WITH_AUDIO)
		if (success) {
			for (auto& current : _playingSounds) {
				if (auto* currentForSplitscreen = runtime_cast<AudioBufferPlayerForSplitscreen>(current.get())) {
					currentForSplitscreen->UpdateViewports(_assignedViewports);
				}
			}
		}
#endif
	}

	void LevelHandler::CommitViewports()
	{
		Viewport::GetChain().clear();
		Vector2i res = theApplication().GetResolution();
		OnInitializeViewport(res.X, res.Y);
	}

	Rendering::UpscaleRenderPassWithClipping& LevelHandler::GetActiveOverlayPass()
	{
		// When the scene is supersampled, the HUD and in-game menu live in a separate native-resolution overlay pass;
		// otherwise they are drawn into the scene pass as usual
		return (_hudOverlayActive ? _hudUpscalePass : _upscalePass);
	}

	SceneNode* LevelHandler::GetHudParentNode()
	{
		return GetActiveOverlayPass().GetNode();
	}

	void LevelHandler::InitializeCamera(Rendering::PlayerViewport& viewport)
	{
		if (viewport._targetActor == nullptr) {
			return;
		}

		viewport._viewBounds = _viewBoundsTarget;

		// The position to focus on, and half of what the view shows of the level at the scale it starts at
		Vector2f focusPos = viewport._targetActor->_pos;
		Vector2f halfView = viewport.GetHalfWorldViewSize();

		// Clamp camera position to level bounds
		if (viewport._viewBounds.W > halfView.X * 2.0f) {
			viewport._cameraPos.X = roundFast(std::clamp(focusPos.X, viewport._viewBounds.X + halfView.X, viewport._viewBounds.X + viewport._viewBounds.W - halfView.X));
		} else {
			viewport._cameraPos.X = roundFast(viewport._viewBounds.X + viewport._viewBounds.W * 0.5f);
		}
		if (viewport._viewBounds.H > halfView.Y * 2.0f) {
			viewport._cameraPos.Y = roundFast(std::clamp(focusPos.Y, viewport._viewBounds.Y + halfView.Y, viewport._viewBounds.Y + viewport._viewBounds.H - halfView.Y));
		} else {
			viewport._cameraPos.Y = roundFast(viewport._viewBounds.Y + viewport._viewBounds.H * 0.5f);
		}

		viewport._cameraLastPos = viewport._cameraPos;
		viewport.ApplyCameraView();
		// The look-ahead of a small view starts where it rests rather than drifting into place (see ResetLookAhead())
		viewport.ResetLookAhead();
	}

	Vector2f LevelHandler::GetCameraPos(Actors::Player* player) const
	{
		for (auto& viewport : _assignedViewports) {
			if (viewport->_targetActor == player) {
				return viewport->_cameraPos;
			}
		}
		return {};
	}

	void LevelHandler::LimitCameraView(Actors::Player* player, Vector2f playerPos, std::int32_t left, std::int32_t width)
	{
		_levelBounds.X = left;
		if (width > 0.0f) {
			_levelBounds.W = width;
		} else {
			_levelBounds.W = _tileMap->GetLevelBounds().X - left;
		}

		Rectf bounds = _levelBounds.As<float>();
		if (left == 0 && width == 0) {
			for (auto& viewport : _assignedViewports) {
				viewport->_viewBounds = bounds;
			}
			_viewBoundsTarget = bounds;
		} else {
			Rendering::PlayerViewport* currentViewport = nullptr;
			float maxViewWidth = 0.0f;
			for (auto& viewport : _assignedViewports) {
				auto size = viewport->GetUnzoomedViewSize();
				if (maxViewWidth < size.X) {
					maxViewWidth = (float)size.X;
				}
				if (viewport->_targetActor == player) {
					currentViewport = viewport.get();
				}
			}

			if (bounds.W < maxViewWidth) {
				bounds.X -= (maxViewWidth - bounds.W);
				bounds.W = maxViewWidth;
			}

			if (_viewBoundsTarget != bounds) {
				_viewBoundsTarget = bounds;

				if (currentViewport != nullptr) {
					float limit = currentViewport->_cameraPos.X - (maxViewWidth * 0.6f);
					if (currentViewport->_viewBounds.X < limit) {
						currentViewport->_viewBounds.W += (currentViewport->_viewBounds.X - limit);
						currentViewport->_viewBounds.X = limit;
					}
				}

				// Warp all other distant players to this player
				for (auto& viewport : _assignedViewports) {
					if (viewport->_targetActor != player) {
						float limit = viewport->_cameraPos.X - (maxViewWidth * 0.6f);
						if (viewport->_viewBounds.X < limit) {
							viewport->_viewBounds.W += (viewport->_viewBounds.X - limit);
							viewport->_viewBounds.X = limit;
						}

						auto pos = viewport->_targetActor->_pos;
						if ((pos.X < bounds.X || pos.X >= bounds.X + bounds.W) && (pos - playerPos).Length() > 100.0f) {
							if (auto* otherPlayer = runtime_cast<Actors::Player>(viewport->_targetActor)) {
								otherPlayer->WarpToPosition(playerPos, WarpFlags::SkipWarpIn);
								if (currentViewport != nullptr) {
									viewport->_ambientLight = currentViewport->_ambientLight;
									viewport->_ambientLightTarget = currentViewport->_ambientLightTarget;
								}
							}
						}
					}
				}
			}
		}
	}

	void LevelHandler::OverrideCameraView(Actors::Player* player, CameraOverride modeX, float x, CameraOverride modeY, float y,
		bool centered, bool instant)
	{
		for (auto& viewport : _assignedViewports) {
			if (viewport->_targetActor == player) {
				viewport->OverrideCamera(modeX, x, modeY, y, centered, instant);
			}
		}
	}

	Rectf LevelHandler::GetCameraView(Actors::Player* player) const
	{
		// The view is placed by its center, half of it from there in whole pixels (see PlayerViewport::UpdateCamera())
		for (auto& viewport : _assignedViewports) {
			if (viewport->_targetActor == player) {
#if defined(WITH_DYNAMIC_SPLITSCREEN)
				if (viewport->IsInCell()) {
					Vector2f size = viewport->GetUnzoomedViewSize().As<float>() * viewport->_cellZoom;
					return Rectf(viewport->_cameraPos.X - floorf(size.X * 0.5f), viewport->_cameraPos.Y - floorf(size.Y * 0.5f), size.X, size.Y);
				}
#endif
				Vector2f halfWorld = viewport->GetHalfWorldViewSize();
				Vector2f worldSize = viewport->GetWorldViewSize();
				return Rectf(viewport->_cameraPos.X - halfWorld.X, viewport->_cameraPos.Y - halfWorld.Y, worldSize.X, worldSize.Y);
			}
		}
		Vector2i size = (_gameArea.W > 0 ? Vector2i(_gameArea.W, _gameArea.H) : GetViewSize());
		return Rectf(-float(size.X / 2), -float(size.Y / 2), float(size.X), float(size.Y));
	}

	void LevelHandler::ShakeCameraView(Actors::Player* player, float duration)
	{
		for (auto& viewport : _assignedViewports) {
			if (viewport->_targetActor == player) {
				viewport->ShakeCameraView(duration);
			}
		}

		PlayerExecuteRumble(player, "Shake"_s);
	}

	void LevelHandler::ShakeCameraViewNear(Vector2f pos, float duration)
	{
		constexpr float MaxDistance = 800.0f;

		for (auto& viewport : _assignedViewports) {
			if (viewport->_targetActor != nullptr && (viewport->_targetActor->_pos - pos).Length() <= MaxDistance) {
				viewport->ShakeCameraView(duration);

				if (auto* player = runtime_cast<Actors::Player>(viewport->_targetActor)) {
					PlayerExecuteRumble(player, "Shake"_s);
				}
			}
		}
	}

	bool LevelHandler::GetTrigger(std::uint8_t triggerId)
	{
		return _tileMap->GetTrigger(triggerId);
	}

	void LevelHandler::SetTrigger(std::uint8_t triggerId, bool newState)
	{
		_tileMap->SetTrigger(triggerId, newState);
	}

	void LevelHandler::SetWeather(WeatherType type, std::uint8_t intensity)
	{
		_weatherType = type;
		_weatherIntensity = intensity;
	}

	bool LevelHandler::BeginPlayMusic(StringView path, bool setDefault, bool forceReload)
	{
		bool result = false;

#if defined(WITH_AUDIO)
		if (_sugarRushMusic != nullptr) {
			_sugarRushMusic->Stop();
		}

		if (!forceReload && _musicCurrentPath == path) {
			// Music is already playing or is paused
			if (_music != nullptr) {
				_music->Play();
			}
			if (setDefault) {
				_musicDefaultPath = path;
			}
			return false;
		}

		if (_music != nullptr) {
			_music->Stop();
		}

		if (!path.empty()) {
			_music = ContentResolver::Get().GetMusic(path, _levelName);
			if (_music != nullptr) {
				_music->SetLooping(true);
				_music->SetGain(PreferencesCache::MasterVolume * PreferencesCache::MusicVolume);
				_music->SetSourceRelative(true);
				_music->Play();
				result = true;
			}
		} else {
			_music = nullptr;
		}

		_musicCurrentPath = path;
		if (setDefault) {
			_musicDefaultPath = path;
		}
#endif

		return result;
	}

	void LevelHandler::UpdatePressedActions()
	{
		ZoneScopedC(0x4876AF);

		auto& input = theApplication().GetInputManager();

		const JoyMappedState* joyStates[ControlScheme::MaxConnectedGamepads];
		std::int32_t joyStatesCount = 0;
		for (std::int32_t i = 0; i < JoyMapping::MaxNumJoysticks && joyStatesCount < std::int32_t(arraySize(joyStates)); i++) {
			if (input.IsJoyMapped(i)) {
				joyStates[joyStatesCount++] = &input.GetJoyMappedState(i);
			}
		}
		if (joyStatesCount < _gamepadCount && _assignedViewports.size() > 1 && _pauseMenu == nullptr && IsPausable()) {
			// The gamepads are taken in order, so the next one would control the player who lost theirs
			PauseGame();
		}
		_gamepadCount = joyStatesCount;

#if defined(WITH_ADMIN_PANEL)
		// The game goes on, but the players do nothing meanwhile
		bool isInputTaken = _root->IsInputTakenByAdministration(false);
		bool isInputReturned = (_wasInputTaken && !isInputTaken);
		_wasInputTaken = isInputTaken;
		if DEATH_UNLIKELY(isInputTaken) {
			_overrideActions = 0;
			_overrideMovement = Vector2f::Zero;
			ResetPressedKeys(false);
		}
		if DEATH_UNLIKELY(_root->IsInputTakenByAdministration(true)) {
			joyStatesCount = 0;
		}
#endif

		for (std::int32_t i = 0; i < ControlScheme::MaxSupportedPlayers; i++) {
			auto& input = _playerInputs[i];
			auto processedInput = ControlScheme::FetchProcessedInput(i,
				_pressedKeys, ArrayView(joyStates, joyStatesCount), input.PressedActions,
				_hud == nullptr || !_hud->IsWeaponWheelVisible(i));

			// The upper half of the mask marks the actions that came from a gamepad
			std::uint32_t newlyPressed = (std::uint32_t)(processedInput.PressedActions & ~input.PressedActions);
			if (newlyPressed != 0) {
				input.LastDevice = ((std::uint32_t)(processedInput.PressedActions >> 32) & newlyPressed) != 0
					? InputDeviceType::Gamepad
					: InputDeviceType::Keyboard;
			}

			input.PressedActionsLast = input.PressedActions;
			input.PressedActions = processedInput.PressedActions;
			input.RequiredMovement = processedInput.Movement;
#if defined(WITH_ADMIN_PANEL)
			if DEATH_UNLIKELY(isInputReturned) {
				// The button that closed the window is still held, it must not do anything in the game
				input.PressedActionsLast = input.PressedActions;
			}
#endif
		}

		// Also apply overriden actions (by touch controls)
		{
			auto& input = _playerInputs[0];
			input.PressedActions |= _overrideActions;

			// overrideMovement is non-zero when a floating joystick is active - use it directly
			if (_overrideMovement.X != 0.0f || _overrideMovement.Y != 0.0f) {
				input.RequiredMovement = _overrideMovement;
			} else {
				// Fallback: derive movement from D-pad override actions
				if ((_overrideActions & (1 << (std::int32_t)PlayerAction::Right)) != 0) {
					input.RequiredMovement.X = 1.0f;
				} else if ((_overrideActions & (1 << (std::int32_t)PlayerAction::Left)) != 0) {
					input.RequiredMovement.X = -1.0f;
				}
				if ((_overrideActions & (1 << (std::int32_t)PlayerAction::Down)) != 0) {
					input.RequiredMovement.Y = 1.0f;
				} else if ((_overrideActions & (1 << (std::int32_t)PlayerAction::Up)) != 0) {
					input.RequiredMovement.Y = -1.0f;
				}
			}
		}
	}

	void LevelHandler::UpdateRichPresence()
	{
#if (defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)) || defined(DEATH_TARGET_UNIX)
		if (!PreferencesCache::EnableDiscordIntegration || !UI::DiscordRpcClient::Get().IsSupported()) {
			return;
		}

		auto p = _levelName.partition('/');

		UI::DiscordRpcClient::RichPresence richPresence;
		if (p[0] == "prince"_s) {
			if (p[2] == "castle1"_s || p[2] == "castle1n"_s) {
				richPresence.LargeImage = "level-prince-01"_s;
			} else if (p[2] == "carrot1"_s || p[2] == "carrot1n"_s) {
				richPresence.LargeImage = "level-prince-02"_s;
			} else if (p[2] == "labrat1"_s || p[2] == "labrat2"_s || p[2] == "labrat3"_s) {
				richPresence.LargeImage = "level-prince-03"_s;
			}
		} else if (p[0] == "rescue"_s) {
			if (p[2] == "colon1"_s || p[2] == "colon2"_s) {
				richPresence.LargeImage = "level-rescue-01"_s;
			} else if (p[2] == "psych1"_s || p[2] == "psych2"_s || p[2] == "psych3"_s) {
				richPresence.LargeImage = "level-rescue-02"_s;
			} else if (p[2] == "beach"_s || p[2] == "beach2"_s) {
				richPresence.LargeImage = "level-rescue-03"_s;
			}
		} else if (p[0] == "flash"_s) {
			if (p[2] == "diam1"_s || p[2] == "diam3"_s) {
				richPresence.LargeImage = "level-flash-01"_s;
			} else if (p[2] == "tube1"_s || p[2] == "tube2"_s || p[2] == "tube3"_s) {
				richPresence.LargeImage = "level-flash-02"_s;
			} else if (p[2] == "medivo1"_s || p[2] == "medivo2"_s || p[2] == "garglair"_s) {
				richPresence.LargeImage = "level-flash-03"_s;
			}
		} else if (p[0] == "monk"_s) {
			if (p[2] == "jung1"_s || p[2] == "jung2"_s) {
				richPresence.LargeImage = "level-monk-01"_s;
			} else if (p[2] == "hell"_s || p[2] == "hell2"_s) {
				richPresence.LargeImage = "level-monk-02"_s;
			} else if (p[2] == "damn"_s || p[2] == "damn2"_s) {
				richPresence.LargeImage = "level-monk-03"_s;
			}
		} else if (p[0] == "secretf"_s) {
			if (p[2] == "easter1"_s || p[2] == "easter2"_s || p[2] == "easter3"_s) {
				richPresence.LargeImage = "level-secretf-01"_s;
			} else if (p[2] == "haunted1"_s || p[2] == "haunted2"_s || p[2] == "haunted3"_s) {
				richPresence.LargeImage = "level-secretf-02"_s;
			} else if (p[2] == "town1"_s || p[2] == "town2"_s || p[2] == "town3"_s) {
				richPresence.LargeImage = "level-secretf-03"_s;
			}
		} else if (p[0] == "xmas98"_s || p[0] == "xmas99"_s) {
			richPresence.LargeImage = "level-xmas"_s;
		} else if (p[0] == "share"_s) {
			richPresence.LargeImage = "level-share"_s;
		}

		if (richPresence.LargeImage.empty()) {
			richPresence.Details = "Playing"_s;
			richPresence.LargeImage = "main-transparent"_s;

			if (!_players.empty())
				switch (_players[0]->GetPlayerType()) {
					default:
					case PlayerType::Jazz: richPresence.SmallImage = "playing-jazz"_s; break;
					case PlayerType::Spaz: richPresence.SmallImage = "playing-spaz"_s; break;
					case PlayerType::Lori: richPresence.SmallImage = "playing-lori"_s; break;
				}
		} else {
			richPresence.Details = "Playing episode"_s;
		}

		if (!_players.empty()) {
			switch (_players[0]->GetPlayerType()) {
				default:
				case PlayerType::Jazz: richPresence.Details += " as Jazz"_s; break;
				case PlayerType::Spaz: richPresence.Details += " as Spaz"_s; break;
				case PlayerType::Lori: richPresence.Details += " as Lori"_s; break;
			}
		}

		UI::DiscordRpcClient::Get().SetRichPresence(richPresence);
#endif
	}

	void LevelHandler::InitializeRumbleEffects()
	{
#if defined(NCINE_HAS_GAMEPAD_RUMBLE)
		if (auto* breakTile = RegisterRumbleEffect("BreakTile"_s)) {
			breakTile->AddToTimeline(10, 1.0f, 0.0f);
		}

		if (auto* hurt = RegisterRumbleEffect("Hurt"_s)) {
			hurt->AddToTimeline(4, 0.15f, 0.0f);
			hurt->AddToTimeline(8, 0.45f, 0.0f);
			hurt->AddToTimeline(12, 0.15f, 0.0f);
		}

		if (auto* die = RegisterRumbleEffect("Die"_s)) {
			die->AddToTimeline(4, 0.9f, 0.3f);
			die->AddToTimeline(8, 0.3f, 0.9f);
			die->AddToTimeline(12, 0.0f, 0.9f);
		}

		if (auto* land = RegisterRumbleEffect("Land"_s)) {
			land->AddToTimeline(4, 0.0f, 0.525f);
		}

		if (auto* spring = RegisterRumbleEffect("Spring"_s)) {
			spring->AddToTimeline(10, 0.0f, 0.8f);
		}

		if (auto* fire = RegisterRumbleEffect("Fire"_s)) {
			fire->AddToTimeline(4, 0.0f, 0.0f, 0.0f, 0.3f);
		}

		if (auto* fireWeak = RegisterRumbleEffect("FireWeak"_s)) {
			fireWeak->AddToTimeline(16, 0.0f, 0.0f, 0.0f, 0.04f);
		}

		if (auto* warp = RegisterRumbleEffect("Warp"_s)) {
			warp->AddToTimeline(2, 0.0f, 0.0f, 0.02f, 0.01f);
			warp->AddToTimeline(6, 0.3f, 0.0f, 0.04f, 0.02f);
			warp->AddToTimeline(10, 0.2f, 0.0f, 0.08f, 0.02f);
			warp->AddToTimeline(13, 0.1f, 0.0f, 0.04f, 0.04f);
			warp->AddToTimeline(16, 0.0f, 0.0f, 0.02f, 0.08f);
			warp->AddToTimeline(20, 0.0f, 0.0f, 0.0f, 0.04f);
			warp->AddToTimeline(22, 0.0f, 0.0f, 0.0f, 0.02f);
		}

		if (auto* shake = RegisterRumbleEffect("Shake"_s)) {
			shake->AddToTimeline(20, 1.0f, 1.0f);
			shake->AddToTimeline(20, 0.6f, 0.6f);
			shake->AddToTimeline(30, 0.2f, 0.2f);
			shake->AddToTimeline(40, 0.2f, 0.0f);
		}
#endif
	}

	RumbleDescription* LevelHandler::RegisterRumbleEffect(StringView name)
	{
#if defined(NCINE_HAS_GAMEPAD_RUMBLE)
		auto it = _rumbleEffects.emplace(name, std::make_shared<RumbleDescription>());
		return (it.second ? it.first->second.get() : nullptr);
#else
		return nullptr;
#endif
	}

	void LevelHandler::PauseGame()
	{
		// Show in-game pause menu
		_pauseMenu = std::make_shared<UI::Menu::InGameMenu>(this);
		if (IsPausable()) {
			// Prevent updating of all level objects
			_rootNode->SetUpdateEnabled(false);
#if defined(NCINE_HAS_GAMEPAD_RUMBLE)
			_rumble.CancelAllEffects();
#endif
		}

#if defined(WITH_AUDIO)
		// Use low-pass filter on music and pause all SFX
		if (_music != nullptr) {
			_music->SetLowPass(0.1f);
		}
		if (IsPausable()) {
			PauseAllSfx();
			// If Sugar Rush music is playing, pause it and play normal music instead
			if (_sugarRushMusic != nullptr && _music != nullptr) {
				_music->Play();
			}
		}
#endif
	}

	void LevelHandler::ResumeGame()
	{
		// Resume all level objects
		_rootNode->SetUpdateEnabled(true);
		// Hide in-game pause menu
		_pauseMenu = nullptr;

#if defined(WITH_AUDIO)
		// If Sugar Rush music was playing, resume it and pause normal music again
		if (_sugarRushMusic != nullptr && _music != nullptr) {
			_music->Pause();
		}
		// Resume all SFX
		ResumeAllSfx();
		if (_music != nullptr) {
			_music->SetLowPass(1.0f);
		}
#endif

		// Mark Menu button as already pressed to avoid some issues
		for (auto& input : _playerInputs) {
			input.PressedActions |= (1ull << (std::int32_t)PlayerAction::Menu);
			input.PressedActionsLast |= (1ull << (std::int32_t)PlayerAction::Menu);
		}
	}

	void LevelHandler::PauseAllSfx()
	{
#if defined(WITH_AUDIO)
		for (auto& sound : _playingSounds) {
			if (sound->IsPlaying()) {
				sound->Pause();
			}
		}
#endif
	}

	void LevelHandler::ResumeAllSfx()
	{
#if defined(WITH_AUDIO)
		for (auto& sound : _playingSounds) {
			if (sound->IsPaused()) {
				sound->Play();
			}
		}
#endif
	}

	void LevelHandler::ShowConsole()
	{
		_console->Show();
	}

	void LevelHandler::HideConsole()
	{
		_console->Hide();
	}

	bool LevelHandler::TryInvokeCheat(StringView line)
	{
		bool isKnown = ApplyCheat(line, {});
#if defined(WITH_ANGELSCRIPT)
		// A level script of JJ2+ is told of every cheat code, also of its own ones, and may replace what it does
		if (_scripts != nullptr && line.hasPrefix("jj"_s) && !line.containsAny(" \t"_s) &&
			IsCheatingAllowed(nullptr) && !_players.empty() && _scripts->OnCheat(line)) {
			_console->WriteLine(UI::MessageLevel::Echo, line);
			_cheatsUsed = true;
			return true;
		}
#endif
		if (!isKnown) {
			return false;
		}

		_console->WriteLine(UI::MessageLevel::Echo, line);
		if (IsCheatingAllowed(nullptr) && !_players.empty()) {
			_cheatsUsed = true;
			ApplyCheat(line, _players);
		} else {
			_console->WriteLine(UI::MessageLevel::Error, _("Cheats are not allowed in current context"));
		}
		return true;
	}

	bool LevelHandler::ApplyCheat(StringView line, ArrayView<Actors::Player* const> targets)
	{
		struct CheatCommand {
			StringView Command;
			StringView Alias;
			void (LevelHandler::*Handler)(ArrayView<Actors::Player* const> targets);
		};

		static const CheatCommand CheatCommands[] = {
			{ "jjkill"_s, "jjk"_s, &LevelHandler::CheatKill },
			{ "jjgod"_s, {}, &LevelHandler::CheatGod },
			{ "jjnext"_s, "jjnxt"_s, &LevelHandler::CheatNext },
			{ "jjguns"_s, "jjammo"_s, &LevelHandler::CheatGuns },
			{ "jjrush"_s, {}, &LevelHandler::CheatRush },
			{ "jjgems"_s, {}, &LevelHandler::CheatGems },
			{ "jjbird"_s, {}, &LevelHandler::CheatBird },
			{ "jjlife"_s, {}, &LevelHandler::CheatLife },
			{ "jjpower"_s, {}, &LevelHandler::CheatPower },
			{ "jjcoins"_s, {}, &LevelHandler::CheatCoins },
			{ "jjmorph"_s, {}, &LevelHandler::CheatMorph },
			{ "jjshield"_s, {}, &LevelHandler::CheatShield },
			{ "jjfly"_s, {}, &LevelHandler::CheatFly },
		};

		for (const auto& cheat : CheatCommands) {
			if (line == cheat.Command || (!cheat.Alias.empty() && line == cheat.Alias)) {
				if (!targets.empty()) {
					(this->*cheat.Handler)(targets);
				}
				return true;
			}
		}

		return false;
	}

	void LevelHandler::CheatKill(ArrayView<Actors::Player* const> targets)
	{
		for (auto* player : targets) {
			player->TakeDamage(INT32_MAX, 0.0f, true);
		}
	}

	void LevelHandler::CheatGod(ArrayView<Actors::Player* const> targets)
	{
		for (auto* player : targets) {
			player->GrantInvulnerability(36000.0f, Actors::Player::InvulnerableType::Shielded);
		}
	}

	void LevelHandler::CheatNext(ArrayView<Actors::Player* const> targets)
	{
		// The invoking player acts as the initiator, so in multiplayer the active game mode can decide what
		// reaching the level exit means for them
		BeginLevelChange(targets[0], ExitType::Warp | ExitType::FastTransition);
	}

	void LevelHandler::CheatGuns(ArrayView<Actors::Player* const> targets)
	{
		std::int32_t weaponCount = (std::int32_t)WeaponType::Count;
#if defined(WITH_ANGELSCRIPT)
		// Scripts of JJ2+ know only the weapons of the original game and index arrays by them
		if (_scripts != nullptr && _scripts->GetContextType() == Scripting::ScriptContextType::Legacy) {
			weaponCount = (std::int32_t)WeaponType::Thunderbolt;
		}
#endif
		for (auto* player : targets) {
			for (std::int32_t i = 0; i < weaponCount; i++) {
				player->AddAmmo((WeaponType)i, 99);
			}
		}
	}

	void LevelHandler::CheatRush(ArrayView<Actors::Player* const> targets)
	{
		for (auto* player : targets) {
			player->ActivateSugarRush(1300.0f);
		}
	}

	void LevelHandler::CheatGems(ArrayView<Actors::Player* const> targets)
	{
		for (auto* player : targets) {
			player->AddGems(0, 5);
		}
	}

	void LevelHandler::CheatBird(ArrayView<Actors::Player* const> targets)
	{
		for (auto* player : targets) {
			player->SpawnBird(0, player->GetPos());
		}
	}

	void LevelHandler::CheatLife(ArrayView<Actors::Player* const> targets)
	{
		for (auto* player : targets) {
			player->AddLives(5);
		}
	}

	void LevelHandler::CheatPower(ArrayView<Actors::Player* const> targets)
	{
		for (auto* player : targets) {
			for (std::int32_t i = 0; i < (std::int32_t)WeaponType::Count; i++) {
				player->AddWeaponUpgrade((WeaponType)i, 0x01);
			}
		}
	}

	void LevelHandler::CheatCoins(ArrayView<Actors::Player* const> targets)
	{
		// Coins are synchronized automatically
		targets[0]->AddCoins(5);
	}

	void LevelHandler::CheatMorph(ArrayView<Actors::Player* const> targets)
	{
		// The original's own cycle, JJ2+ documents it as Jazz - Spaz - Lori - Bird - Frog - Bird2. The second bird is also
		// what the bird monitor gives, see PowerUpMorphMonitor.
		const auto nextType = [](PlayerType type) {
			switch (type) {
				case PlayerType::Jazz: return PlayerType::Spaz;
				case PlayerType::Spaz: return PlayerType::Lori;
				case PlayerType::Lori: return PlayerType::Bird;
				case PlayerType::Bird: return PlayerType::Frog;
				case PlayerType::Frog: return PlayerType::Bird2;
				default: return PlayerType::Jazz;
			}
		};

		// A character whose sprites aren't available (as in the shareware data) is skipped, MorphTo() refuses it, the next one
		// of the cycle is tried, around to where it started at most
		Actors::Player* player = targets[0];
		PlayerType currentType = player->GetPlayerType();
		PlayerType newType = currentType;
		for (std::int32_t i = 0; i < 6; i++) {
			newType = nextType(newType);
			if (newType == currentType || player->MorphTo(newType)) {
				break;
			}
		}
	}

	void LevelHandler::CheatShield(ArrayView<Actors::Player* const> targets)
	{
		for (auto* player : targets) {
			ShieldType shieldType = (ShieldType)(((std::int32_t)player->GetActiveShield() + 1) % (std::int32_t)ShieldType::Count);
			player->SetShield(shieldType, 40.0f * FrameTimer::FramesPerSecond);
		}
	}


	void LevelHandler::CheatFly(ArrayView<Actors::Player* const> targets)
	{
		for (auto* player : targets) {
			PlayerType playerType = player->GetPlayerType();
			if (playerType != PlayerType::Jazz &&
				playerType != PlayerType::Spaz &&
				playerType != PlayerType::Lori) {
				continue;
			}

			if (player->IsInWater()) {
				player->EnableFlyCheat(false);
				continue;
			}

			Actors::Player::Modifier nextModifier;
			switch (player->GetModifier()) {
				case Actors::Player::Modifier::None:    nextModifier = Actors::Player::Modifier::Copter;   break;
				case Actors::Player::Modifier::Copter:  nextModifier = Actors::Player::Modifier::Airboard; break;
				default:                                nextModifier = Actors::Player::Modifier::None;     break;
			}
			if (nextModifier == Actors::Player::Modifier::Copter) {
				player->EnableFlyCheat(true);
			}
			player->SetModifier(nextModifier);
		}
	}

#if defined(WITH_IMGUI)
	ImVec2 LevelHandler::WorldPosToScreenSpace(Vector2f pos, const Rendering::PlayerViewport& viewport)
	{
		Rectf bounds = viewport.GetBounds();
		Vector2i originalSize = _upscalePass.GetViewSize();
		Vector2f upscaledSize = _upscalePass.GetTargetSize();
		Vector2f halfView = bounds.Center();
		const float scale = viewport.GetCameraScale();
		return ImVec2(
			((pos.X - viewport._cameraPos.X) * scale + halfView.X) * upscaledSize.X / originalSize.X,
			((pos.Y - viewport._cameraPos.Y) * scale + halfView.Y) * upscaledSize.Y / originalSize.Y
		);
	}
#endif

	LevelHandler::PlayerInput::PlayerInput()
		: PressedActions(0), PressedActionsLast(0), Frozen(false),
#if defined(DEATH_TARGET_ANDROID) || defined(DEATH_TARGET_IOS)
			LastDevice(InputDeviceType::Touch)
#elif defined(NCINE_HAS_KEYBOARD) && !defined(DEATH_TARGET_SWITCH)
			LastDevice(InputDeviceType::Keyboard)
#else
			LastDevice(InputDeviceType::Gamepad)
#endif
	{
	}
}
