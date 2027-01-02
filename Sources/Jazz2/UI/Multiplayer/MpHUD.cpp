#include "MpHUD.h"

#if defined(WITH_MULTIPLAYER)

#include "../Menu/MenuResources.h"
#include "../Menu/Tweening.h"
#include "../../Actors/Multiplayer/PlayerOnServer.h"
#include "../../Actors/Multiplayer/StateInterpolationBuffer.h"
#include "../../Multiplayer/AdminClient.h"
#include "../../Multiplayer/SpectatorCamera.h"
#include "../../Multiplayer/MpLevelHandler.h"
#include "../../ContentResolver.h"
#include "../../PreferencesCache.h"
#include "../../Tiles/TileSet.h"

#if defined(WITH_ANGELSCRIPT)
#	include "../../Scripting/LevelScriptLoader.h"
#endif

#include "../../../nCine/Application.h"
#include "../../../nCine/Input/IInputManager.h"

#include "../../../nCine/Graphics/RenderQueue.h"
#include "../../../nCine/Graphics/Texture.h"
#include "../../../nCine/Graphics/RHI/RhiFwd.h"	// RHI_CAP_SHADERS (a header macro, not a build define)

#include <Core/I18n.h>

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace Jazz2::Multiplayer;
using namespace Jazz2::Actors::Multiplayer;
using namespace Jazz2::Multiplayer::GameModes;

namespace Jazz2::UI::Multiplayer
{
	namespace Resources
	{
		static constexpr AnimState WeaponBlasterJazz = (AnimState)0;
		static constexpr AnimState WeaponBlasterSpaz = (AnimState)1;
		static constexpr AnimState WeaponBlasterLori = (AnimState)2;
		static constexpr AnimState WeaponBouncer = (AnimState)3;
		static constexpr AnimState WeaponFreezer = (AnimState)4;
		static constexpr AnimState WeaponSeeker = (AnimState)5;
		static constexpr AnimState WeaponRF = (AnimState)6;
		static constexpr AnimState WeaponToaster = (AnimState)7;
		static constexpr AnimState WeaponTNT = (AnimState)8;
		static constexpr AnimState WeaponPepper = (AnimState)9;
		static constexpr AnimState WeaponElectro = (AnimState)10;
		static constexpr AnimState WeaponThunderbolt = (AnimState)11;
		static constexpr AnimState WeaponPowerUpBlasterJazz = (AnimState)20;
		static constexpr AnimState WeaponPowerUpBlasterSpaz = (AnimState)21;
		static constexpr AnimState WeaponPowerUpBlasterLori = (AnimState)22;
		static constexpr AnimState WeaponPowerUpBouncer = (AnimState)23;
		static constexpr AnimState WeaponPowerUpFreezer = (AnimState)24;
		static constexpr AnimState WeaponPowerUpSeeker = (AnimState)25;
		static constexpr AnimState WeaponPowerUpRF = (AnimState)26;
		static constexpr AnimState WeaponPowerUpToaster = (AnimState)27;
		static constexpr AnimState WeaponPowerUpTNT = (AnimState)28;
		static constexpr AnimState WeaponPowerUpPepper = (AnimState)29;
		static constexpr AnimState WeaponPowerUpElectro = (AnimState)30;
		static constexpr AnimState WeaponPowerUpThunderbolt = (AnimState)31;
		static constexpr AnimState WeaponToasterDisabled = (AnimState)47;
		static constexpr AnimState CharacterJazz = (AnimState)60;
		static constexpr AnimState CharacterSpaz = (AnimState)61;
		static constexpr AnimState CharacterLori = (AnimState)62;
		static constexpr AnimState CharacterFrog = (AnimState)63;
		static constexpr AnimState Heart = (AnimState)70;
		static constexpr AnimState PickupGemRed = (AnimState)71;
		static constexpr AnimState PickupGemGreen = (AnimState)72;
		static constexpr AnimState PickupGemBlue = (AnimState)73;
		static constexpr AnimState PickupGemPurple = (AnimState)74;
		static constexpr AnimState PickupCoin = (AnimState)75;
		static constexpr AnimState PickupFood = (AnimState)76;
		static constexpr AnimState PickupCarrot = (AnimState)77;
		static constexpr AnimState PickupStopwatch = (AnimState)78;
		static constexpr AnimState BossHealthBar = (AnimState)79;
		static constexpr AnimState WeaponWheel = (AnimState)80;
		static constexpr AnimState WeaponWheelInner = (AnimState)81;
		static constexpr AnimState WeaponWheelDim = (AnimState)82;
		static constexpr AnimState TargetArrow = (AnimState)90;
		static constexpr AnimState TouchDpad = (AnimState)100;
		static constexpr AnimState TouchFire = (AnimState)101;
		static constexpr AnimState TouchJump = (AnimState)102;
		static constexpr AnimState TouchRun = (AnimState)103;
		static constexpr AnimState TouchChange = (AnimState)104;
		static constexpr AnimState TouchPause = (AnimState)105;
	}

	using namespace Jazz2::UI::Multiplayer::Resources;

	// Multiplayer HUD elements are scaled by this factor in splitscreen so they take less of the smaller viewport
	static constexpr float SplitscreenHudScale = 0.7f;
	// Distance of the minimap from the edges of the view
	static constexpr float MinimapMargin = 8.0f;

	// Critically damped spring, keeps the velocity across the steps of a target updated only now and then
	static void SmoothDamp(Vector2f& pos, Vector2f& velocity, Vector2f target, float smoothTime, float deltaTime)
	{
		float omega = 2.0f / smoothTime;
		float x = omega * deltaTime;
		float decay = 1.0f / (1.0f + x + 0.48f * x * x + 0.235f * x * x * x);
		Vector2f change = pos - target;
		Vector2f temp = (velocity + change * omega) * deltaTime;
		velocity = (velocity - temp * omega) * decay;
		pos = target + (change + temp) * decay;
	}

	// Fades a font color, the colorized shader takes its alpha as 0.25 (hidden) to 0.5 (opaque) and beyond
	static Colorf FadeFontColor(const Colorf& color, float alpha)
	{
		if (color.R >= 300.0f) {
			return Colorf(color.R, color.G, color.B, color.A * alpha);
		}
		float opacity = std::clamp(1.0f + (color.A - 0.5f) * 4.0f, 0.0f, 1.0f) * alpha;
		return Colorf(color.R, color.G, color.B, 0.25f + opacity * 0.25f);
	}

	MpHUD::MpHUD(Jazz2::Multiplayer::MpLevelHandler* levelHandler)
		: HUD(levelHandler), _countdownTimeLeft(0.0f), _hudScale(1.0f),
#if defined(WITH_DYNAMIC_SPLITSCREEN)
			_isDrawingCell(false), _drawsSharedElements(false),
#endif
			_menuMetadata(nullptr), _minimapCacheKey(0)
	{
		auto& resolver = ContentResolver::Get();
		_mediumFont = resolver.GetFont(FontType::Medium);
	}

	void MpHUD::OnUpdate(float timeMult)
	{
		HUD::OnUpdate(timeMult);

		if (_countdownTimeLeft > 0.0f) {
			_countdownTimeLeft -= timeMult;
		}

		UpdateMinimapDots(timeMult);
		UpdateSpectateHud(timeMult);
	}

	float MpHUD::GetHudScale(const Rectf& view) const
	{
		// Any viewport smaller than the part of the view the world is shown in
		Rectf area = _levelHandler->GetHudGameArea();
		return (view.W < area.W - 1.0f || view.H < area.H - 1.0f ? SplitscreenHudScale : 1.0f);
	}

	void MpHUD::UpdateSpectateHud(float timeMult)
	{
		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);

		bool isSpectating[ControlScheme::MaxSupportedPlayers] = {};
		for (const auto& viewport : mpLevelHandler->_assignedViewports) {
			auto* player = runtime_cast<MpPlayer>(viewport->GetTargetActor());
			if (player == nullptr || player->GetPlayerType() != PlayerType::Spectate || player->GetPlayerIndex() >= ControlScheme::MaxSupportedPlayers) {
				continue;
			}

			std::int32_t playerIndex = player->GetPlayerIndex();
			isSpectating[playerIndex] = true;
			auto& state = _spectateHud[playerIndex];

			state.Shown = std::min(state.Shown + timeMult * 0.04f, 1.0f);

			std::uint32_t followedActorId = mpLevelHandler->GetSpectateFollowActorId();
			if (followedActorId != state.FollowedActorId) {
				// The candidates are sorted by their IDs, so the order of the IDs tells which way the camera went
				state.SwitchDirection = (followedActorId != MpLevelHandler::SpectateFreeCamera && state.FollowedActorId != MpLevelHandler::SpectateFreeCamera &&
					followedActorId < state.FollowedActorId ? -1 : 1);
				state.FollowedActorId = followedActorId;
				state.SwitchAnim = 1.0f;
			} else if (state.SwitchAnim > 0.0f) {
				state.SwitchAnim = std::max(state.SwitchAnim - timeMult * 0.07f, 0.0f);
			}

			float joinProgress = player->GetSpectateJoinProgress();
			bool joinPending = player->IsSpectateJoinPending();
			if (joinProgress > 0.0f || joinPending) {
				state.JoinAnim = std::min(state.JoinAnim + timeMult * 0.12f, 1.0f);
				state.JoinProgress = (joinPending ? 1.0f : joinProgress);
			} else if (state.JoinAnim > 0.0f) {
				// Fades out with the progress it had, so a released button doesn't empty the bar first
				state.JoinAnim = std::max(state.JoinAnim - timeMult * 0.08f, 0.0f);
			}

			if (mpLevelHandler->IsSpectateFocusLocking(player)) {
				state.FocusAnim = std::min(state.FocusAnim + timeMult * 0.04f, 1.0f);
			} else if (state.FocusAnim > 0.0f) {
				state.FocusAnim = std::max(state.FocusAnim - timeMult * 0.08f, 0.0f);
			}
		}

		for (std::int32_t i = 0; i < ControlScheme::MaxSupportedPlayers; i++) {
			if (!isSpectating[i]) {
				_spectateHud[i] = SpectateHudState();
			}
		}
	}

	void MpHUD::UpdateMinimapDots(float timeMult)
	{
		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);

		// The server has the real positions of everyone
		if (mpLevelHandler->_isServer || mpLevelHandler->_orderedRaceCheckpoints.size() < 2) {
			_minimapDots.clear();
			return;
		}

		// Far players arrive every MpLevelHandler::FarPlayerUpdateInterval updates, nearby ones need almost no smoothing
		constexpr float FarSmoothTime = 0.12f;
		constexpr float NearSmoothTime = 0.03f;
		constexpr float MaxStep = StateInterpolationBuffer::MaxInterpolatedDistance;

		Vector2f center;
		bool hasFarPlayers = false;
		if (!mpLevelHandler->_players.empty()) {
			auto* player = mpLevelHandler->_players[0];
			center = player->GetPos();
			// A spectator is sent every player at the full rate
			hasFarPlayers = (player->GetPlayerType() != PlayerType::Spectate);
		}

		float deltaTime = timeMult * FrameTimer::SecondsPerFrame;

		for (auto& [actorId, dot] : _minimapDots) {
			dot.IsSeen = false;
		}

		for (const auto& [actorId, playerName] : mpLevelHandler->_playerNames) {
			if (actorId == mpLevelHandler->_lastSpawnedActorId || playerName.IsSpectating) {
				continue;
			}
			auto it = mpLevelHandler->_remoteActors.find(actorId);
			if (it == mpLevelHandler->_remoteActors.end() || it->second == nullptr) {
				continue;
			}

			Vector2f target = it->second->GetPos();
			auto dotIt = _minimapDots.find(actorId);
			if (dotIt == _minimapDots.end() || (target - dotIt->second.Target).SqrLength() > MaxStep * MaxStep ||
				(target - dotIt->second.Pos).SqrLength() > 4.0f * MaxStep * MaxStep) {
				// New, warped or respawned, so it jumps right there
				_minimapDots[actorId] = MinimapDot{target, Vector2f::Zero, target, true};
				continue;
			}

			auto& dot = dotIt->second;
			bool isFar = (hasFarPlayers && (std::abs(target.X - center.X) > MpLevelHandler::RelevanceEnterHalfWidth ||
				std::abs(target.Y - center.Y) > MpLevelHandler::RelevanceEnterHalfHeight));
			if (deltaTime > 0.0f) {
				SmoothDamp(dot.Pos, dot.Velocity, target, isFar ? FarSmoothTime : NearSmoothTime, deltaTime);
			}
			dot.Target = target;
			dot.IsSeen = true;
		}

		SmallVector<std::uint32_t, 4> gone;
		for (const auto& [actorId, dot] : _minimapDots) {
			if (!dot.IsSeen) {
				gone.push_back(actorId);
			}
		}
		for (std::uint32_t actorId : gone) {
			_minimapDots.erase(actorId);
		}
	}

	bool MpHUD::OnDraw(RenderQueue& renderQueue)
	{
		// Reset the per-frame minimap mesh pools before the base class triggers OnDrawScore (which draws the minimap)
		_minimapLine.BeginFrame();

		if (!HUD::OnDraw(renderQueue)) {
			return false;
		}

		std::int32_t charOffset = 0;
		Rectf safeView = GetSafeView();

		DrawRoundResults();

		if (_countdownTimeLeft > 0.0f) {
			float textScale = 2.0f - std::min(_countdownTimeLeft / FrameTimer::FramesPerSecond, 1.0f);
			Colorf textColor = Font::DefaultColor;
			textColor.A = std::min(_countdownTimeLeft / FrameTimer::FramesPerSecond, 0.5f) * 2.0f;
			_mediumFont->DrawString(this, _countdownText, charOffset, safeView.X + safeView.W * 0.5f,
				safeView.Y + safeView.H * 0.5f, FontLayer + 20, Alignment::Center, textColor, textScale, 0.0f, 0.0f, 0.0f);
		}

		if (PreferencesCache::PerformanceMetrics == PerformanceMetricsLevel::Basic) {
			// Sits immediately left of the frame rate counter the base HUD draws, so it follows the same edge; the
			// detailed metrics have a row for it instead, see OnAddPerformanceMetrics()
			float debugX = safeView.X + safeView.W - 44.0f;
			float debugY = safeView.Y + 1.0f;
			std::int32_t debugCharOffset = 0;
			auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);
			if (mpLevelHandler->_isServer) {
#if defined(DEATH_DEBUG)
				char debugBuffer[64];
				std::size_t length = formatInto(debugBuffer, "{:.1f} KB/s |", mpLevelHandler->_debugUpdateBytesPerSec / 1024.0f);
				_smallFont->DrawString(this, { debugBuffer, length }, debugCharOffset, debugX, debugY,
					200, Alignment::TopRight, Font::DefaultColor, 0.8f);
#endif
			} else {
				auto rtt = mpLevelHandler->_networkManager->GetRoundTripTimeMs();
				if (rtt > 0) {
					char debugBuffer[64];
					std::size_t length = formatInto(debugBuffer, "{} ms |", rtt);
					_smallFont->DrawString(this, { debugBuffer, length }, debugCharOffset, debugX, debugY,
						200, Alignment::TopRight, Font::DefaultColor, 0.8f);
				}
			}
		}

		return true;
	}

	void MpHUD::OnAddPerformanceMetrics(PerformanceOverlay& overlay)
	{
		HUD::OnAddPerformanceMetrics(overlay);

		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);
		char value[32];
		if (mpLevelHandler->_isServer) {
#if defined(DEATH_DEBUG)
			overlay.AddRow("Net sent"_s, { value, formatInto(value, "{:.1f} KB/s", mpLevelHandler->_debugUpdateBytesPerSec / 1024.0f) });
#endif
			return;
		}

		NetworkManagerBase::ConnectionStatistics stats;
		if (!mpLevelHandler->_networkManager->GetConnectionStatistics(stats)) {
			return;
		}
		overlay.AddRow("Ping"_s, { value, formatInto(value, "{} ms", stats.RoundTripTimeMs) });
		if (stats.RoundTripTimeVarianceMs >= 0) {
			overlay.AddRow("Jitter"_s, { value, formatInto(value, "{} ms", stats.RoundTripTimeVarianceMs) });
		}
		if (stats.PacketLoss >= 0.0f) {
			overlay.AddRow("Loss"_s, { value, formatInto(value, "{:.1f}%", stats.PacketLoss) });
		}
	}

	void MpHUD::ShowCountdown(std::int32_t secsLeft)
	{
		StringView sfxName;
		if (secsLeft > 0) {
			char buffer[16];
			u32tos(secsLeft, buffer);
			_countdownText = buffer;
			sfxName = "Countdown"_s;
		} else {
			_countdownText = "Go!"_s;
			sfxName = "CountdownEnd"_s;

		}
		_countdownTimeLeft = FrameTimer::FramesPerSecond;

#if defined(WITH_AUDIO)
		auto it = _metadata->Sounds.find(String::nullTerminatedView(sfxName));
		if (it != _metadata->Sounds.end() && ContentResolver::Get().ResolveSound(it->second)) {
			_levelHandler->PlaySfx(nullptr, sfxName, &it->second.Buffers[0]->Buffer, Vector3f::Zero, true, 1.0f, 1.0f, SfxFlags::None);
		}
#endif
	}

	void MpHUD::OnDrawOverview(const Rectf& view, const Rectf& adjustedView, Actors::Player* player)
	{
		HUD::OnDrawOverview(view, adjustedView, player);

		char stringBuffer[32];
		std::int32_t charOffset = 0, charOffsetShadow = 0;

		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);

		if (mpLevelHandler->_levelState == MpLevelHandler::LevelState::PreGame) {
			float timeLeftSecs = mpLevelHandler->_gameTimeLeft / FrameTimer::FramesPerSecond;
			std::int32_t minutes = std::max<std::int32_t>(0, (std::int32_t)(timeLeftSecs / 60));
			std::int32_t seconds = std::max<std::int32_t>(0, (std::int32_t)fmod(timeLeftSecs, 60));
			std::int32_t milliseconds = std::max<std::int32_t>(0, (std::int32_t)(fmod(timeLeftSecs, 1) * 100));

			std::size_t length = formatInto(stringBuffer, "{}:{:.2}:{:.2}", minutes, seconds, milliseconds);
			// TRANSLATORS: Shown in the HUD in multiplayer before a round starts, {} is the remaining time (minutes:seconds:hundredths)
			auto gameStartsInText = _f("Game starts in {}", StringView { stringBuffer, length });
			if constexpr (Font::ShadowsEnabled) {
				_smallFont->DrawString(this, gameStartsInText, charOffsetShadow, view.X + 17.0f, view.Y + 20.0f + 1.0f, FontShadowLayer,
					Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			}
			_smallFont->DrawString(this, gameStartsInText, charOffset, view.X + 17.0f, view.Y + 20.0f, FontLayer,
				Alignment::TopLeft, Font::DefaultColor, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
		} else if (mpLevelHandler->_levelState == MpLevelHandler::LevelState::WaitingForMinPlayers) {
			// TRANSLATORS: Shown in the HUD in multiplayer until enough players join to start a round, {} is number of players still needed
			auto waitingText = _fn("Waiting for {} more player", "Waiting for {} more players", mpLevelHandler->_waitingForPlayerCount, mpLevelHandler->_waitingForPlayerCount);
			if constexpr (Font::ShadowsEnabled) {
				_smallFont->DrawString(this, waitingText, charOffsetShadow, view.X + 17.0f, view.Y + 20.0f + 1.0f, FontShadowLayer,
					Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			}
			_smallFont->DrawString(this, waitingText, charOffset, view.X + 17.0f, view.Y + 20.0f, FontLayer,
				Alignment::TopLeft, Font::DefaultColor, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
		} else if (mpLevelHandler->_levelState == MpLevelHandler::LevelState::Running && mpLevelHandler->_overtimeStarted) {
			// Somebody already finished the race, so the players still on the track are running out of time
			float hudScale = GetHudScale(view);
			float overtimeX, overtimeY;
			if (player->GetPlayerType() == PlayerType::Spectate) {
				// Spectators get no race HUD at all, only the "Spectating" label this goes right underneath
				overtimeX = view.X + 10.0f;
				overtimeY = view.Y + 20.0f;
			} else {
				// To the right of the lap timer, which GameModes::RaceMode::OnDrawHUD() draws with the medium font at
				// scale 0.7 starting at view.X + 94 - measured (not hardcoded) so the gap holds at any font size
				overtimeX = view.X + 94.0f + _mediumFont->MeasureString("00:00:00"_s, 0.7f * hudScale, 1.0f).X + 12.0f;
				overtimeY = view.Y + 10.0f;
			}

			std::int32_t secsLeft = std::max<std::int32_t>(0, (std::int32_t)(mpLevelHandler->_overtimeTimeLeft * FrameTimer::SecondsPerFrame));
			// TRANSLATORS: Shown in the HUD in a multiplayer race after the first player finished, {} is number of seconds left to finish, "s" stands for seconds, keep it short
			auto overtimeText = _f("Finish in {} s", secsLeft);
			// The last few seconds are marked in the same red the multiplayer error messages use
			Colorf overtimeColor = (secsLeft <= 10 ? Colorf(0.6f, 0.41f, 0.40f, 0.5f) : Font::DefaultColor);
			if constexpr (Font::ShadowsEnabled) {
				_smallFont->DrawString(this, overtimeText, charOffsetShadow, overtimeX, overtimeY + 1.0f, FontShadowLayer,
					Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.9f * hudScale, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			}
			_smallFont->DrawString(this, overtimeText, charOffset, overtimeX, overtimeY, FontLayer,
				Alignment::TopLeft, overtimeColor, 0.9f * hudScale, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
		}
	}

	Rectf MpHUD::GetTeamScoreArea(const Rectf& view) const
	{
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (_isDrawingCell) {
			// In the middle of the screen
			Rectf area;
			if (_drawsSharedElements) {
				area = GetSafeView();
				area.Intersect(_levelHandler->GetHudGameArea());
			}
			return area;
		}
#endif
		return view;
	}

	void MpHUD::OnDrawScore(const Rectf& view, Actors::Player* player)
	{
		std::int32_t charOffset = 0, charOffsetShadow = 0;

		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);
		const auto& serverConfig = mpLevelHandler->_networkManager->GetServerConfiguration();

		bool drawnByScript = false;
#if defined(WITH_ANGELSCRIPT)
		if (auto& scripts = mpLevelHandler->_scripts) {
			// Cooperation shows only the score, what the other modes show belongs to the mode
			bool scoreDrawn = scripts->OnDraw(this, player, view, Scripting::DrawType::Score);
			bool modeDrawn = scripts->OnDraw(this, player, view, Scripting::DrawType::GameModeHUD);
			drawnByScript = (serverConfig.GameMode == MpGameMode::Cooperation ? scoreDrawn : modeDrawn);
		}
#endif

		if DEATH_UNLIKELY(mpLevelHandler->_levelState != MpLevelHandler::LevelState::Running) {
			return;
		}

		// Shrink the multiplayer HUD in splitscreen (any viewport smaller than the full screen) so it takes less room
		_hudScale = GetHudScale(view);
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		const auto* viewport = GetPlayerViewport(player);
		_isDrawingCell = (viewport != nullptr && viewport->IsInCell());
		_drawsSharedElements = (_isDrawingCell && HasSharedElements(*viewport));
#endif

		// Team score header (centered at the top) in team game modes
		if (IsTeamGameMode(serverConfig.GameMode) && !drawnByScript) {
			std::uint8_t teamCount = (std::uint8_t)mpLevelHandler->_teamScores.size();
			Rectf scoreArea = GetTeamScoreArea(view);
			if (teamCount >= 2 && scoreArea.W > 0.0f) {
				char teamBuffer[16];
				float spacing = GetTeamScoreSpacing();
				float startX = scoreArea.X + scoreArea.W * 0.5f - spacing * (teamCount - 1) * 0.5f;
				for (std::uint8_t team = 0; team < teamCount; team++) {
					float x = startX + team * spacing;
					std::size_t length = formatInto(teamBuffer, "{}", mpLevelHandler->_teamScores[team]);
					if constexpr (Font::ShadowsEnabled) {
						_mediumFont->DrawString(this, { teamBuffer, length }, charOffsetShadow, x, scoreArea.Y + 5.0f + 2.0f, FontShadowLayer,
							Alignment::Top, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.9f * _hudScale, 0.0f, 0.0f, 0.0f, 0.0f);
					}
					_mediumFont->DrawString(this, { teamBuffer, length }, charOffset, x, scoreArea.Y + 5.0f, FontLayer,
						Alignment::Top, GetTeamColor(team), 0.9f * _hudScale, 0.0f, 0.0f, 0.0f, 0.0f);
				}
			}
		}

		// Each game mode draws its own score HUD via IGameMode::OnDrawHUD (dispatched here); when no game mode is
		// active (MpGameMode::Unknown) there is nothing to draw.
		if (!drawnByScript) {
			mpLevelHandler->DrawActiveGameModeHUD(*this, player, view);
		}

		// The minimap is not up to the game mode, the server decides whether it's allowed (see DrawMinimap())
		DrawMinimap(view, player);
	}

	void MpHUD::OnDrawSpectate(const Rectf& view, const Rectf& adjustedView, Actors::Player* player)
	{
		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);

		// A spectator has no score HUD of its own, but the leaderboard and the minimap are scaled the same way the
		// players' HUD is (see OnDrawScore()), so they don't take over a small splitscreen viewport
		_hudScale = GetHudScale(view);

		DrawPlayerTags(view);
		// The controls are needed before the round starts too, a spectator can join during the pre-game
		DrawSpectateControls(view, adjustedView, player);

		if DEATH_UNLIKELY(mpLevelHandler->_levelState != MpLevelHandler::LevelState::Running) {
			return;
		}

		// Everything a spectator is here to watch: where everyone is, and who is winning. Both are drawn directly
		// rather than through the game mode, whose part of the HUD describes a player that isn't in the round.
		DrawMinimap(view, player);
		DrawPositionInRound(view, player);
	}

	void MpHUD::DrawPlayerTags(const Rectf& view)
	{
		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);
		const auto* spectatorCamera = mpLevelHandler->GetSpectatorCamera();
		if (spectatorCamera == nullptr || mpLevelHandler->_assignedViewports.empty()) {
			return;
		}
		bool showsTags = spectatorCamera->ShowsPlayerTags();
		std::uint32_t markedActorId = spectatorCamera->GetMarkedActorId();
		if (!showsTags && markedActorId == MpLevelHandler::SpectateFreeCamera) {
			return;
		}

		const auto& viewport = *mpLevelHandler->_assignedViewports[0];
		const float s = _hudScale;
		const float toHud = view.W / std::max(float(viewport.GetViewportSize().X), 1.0f);
		// Smaller in a larger view, but still readable
		const float ts = s * std::clamp(0.4f + 0.6f * viewport.GetCameraScale(), 0.6f, 1.25f);
		auto* gameMode = mpLevelHandler->GetActiveGameMode();
		bool teamMode = IsTeamGameMode(mpLevelHandler->_networkManager->GetServerConfiguration().GameMode);
		auto client = mpLevelHandler->_networkManager->GetAdminClient();

		SmallVector<std::uint32_t, 0> candidates;
		mpLevelHandler->CollectSpectateFollowCandidates(candidates);
		for (std::uint32_t actorId : candidates) {
			Vector2f worldPos;
			if (!mpLevelHandler->TryGetSpectatablePlayerPos(actorId, worldPos)) {
				continue;
			}
			// In whole pixels as the player is drawn
			worldPos = Vector2f(std::floor(worldPos.X), std::floor(worldPos.Y));
			Vector2f pos = viewport.WorldToView(worldPos) * toHud + Vector2f(view.X, view.Y);
			if (pos.X < view.X || pos.Y < view.Y || pos.X > view.X + view.W || pos.Y > view.Y + view.H) {
				continue;
			}

			// How large the player is in the view, but never too small to be seen
			float half = std::max(20.0f * viewport.GetCameraScale() * toHud, 6.0f * s);
			if (actorId == markedActorId) {
				Colorf frameColor(1.0f, 0.86f, 0.5f, 0.9f);
				float left = std::round(pos.X - half), top = std::round(pos.Y - half), size = std::round(half * 2.0f), thickness = std::max(1.0f, std::round(s));
				DrawSolid(Vector2f(left, top), 160, Vector2f(size, thickness), frameColor);
				DrawSolid(Vector2f(left, top + size - thickness), 160, Vector2f(size, thickness), frameColor);
				DrawSolid(Vector2f(left, top), 160, Vector2f(thickness, size), frameColor);
				DrawSolid(Vector2f(left + size - thickness, top), 160, Vector2f(thickness, size), frameColor);
			}
			if (!showsTags) {
				continue;
			}

			StringView name = mpLevelHandler->GetSpectatablePlayerName(actorId);
			const AdminPlayer* info = nullptr;
			for (const AdminPlayer& item : client->GetPlayers()) {
				if (item.PlayerIndex == actorId && (item.Flags & AdminPlayer::LeftFlag) == 0) {
					info = &item;
					break;
				}
			}

			float x = std::round(pos.X), y = std::round(pos.Y - half - 8.0f * ts);
			if (info != nullptr && info->MaxHealth > 0 && info->MaxHealth < 1000) {
				// A race has no health to show
				float width = std::round(30.0f * ts), height = std::max(1.0f, std::round(2.0f * ts)), left = std::round(x - width * 0.5f);
				float part = std::clamp(float(info->Health) / float(info->MaxHealth), 0.0f, 1.0f);
				DrawSolid(Vector2f(left - 1.0f, y - 1.0f), 150, Vector2f(width + 2.0f, height + 2.0f), Colorf(0.0f, 0.0f, 0.0f, 0.6f));
				DrawSolid(Vector2f(left, y), 155, Vector2f(std::round(width * part), height), part > 0.35f ? Colorf(0.45f, 0.8f, 0.4f, 0.9f) : Colorf(0.9f, 0.35f, 0.3f, 0.9f));
			}

			String text = (info != nullptr && (info->Flags & AdminPlayer::LocalFlag) == 0 ? format("{}  {} ms", name, info->PingMs) : String(name));
			std::int32_t charOffset = 0, charOffsetShadow = 0;
			Colorf color = (teamMode ? GetTeamColor(mpLevelHandler->GetSpectatablePlayerTeam(actorId)) : Font::DefaultColor);
			bool isBusy;
			std::uint8_t modeFlags;
			mpLevelHandler->GetSpectatablePlayerState(actorId, isBusy, modeFlags);
			if (isBusy) {
				// The same colors as of the names in the level
				color = Colorf(0.6f, 0.42f, 0.42f);
			} else if (info != nullptr && info->IdleSecs > 60) {
				color = Colorf(0.42f, 0.48f, 0.54f);
			}
			float textY = std::round(y - 7.0f * ts);
			_smallFont->DrawString(this, text, charOffsetShadow, x, textY + 1.0f, 158, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.5f), 0.7f * ts, 0.0f, 0.0f, 0.0f, 0.0f, 0.8f);
			_smallFont->DrawString(this, text, charOffset, x, textY, 160, Alignment::Center, color, 0.7f * ts, 0.0f, 0.0f, 0.0f, 0.0f, 0.8f);
			if (gameMode != nullptr && modeFlags != 0) {
				StringView role = gameMode->GetRoleLabel(modeFlags);
				if (!role.empty()) {
					std::int32_t roleOffset = 0, roleOffsetShadow = 0;
					float roleY = std::round(textY - 10.0f * ts);
					_smallFont->DrawString(this, role, roleOffsetShadow, x, roleY + 1.0f, 158, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.5f), 0.7f * ts, 0.0f, 0.0f, 0.0f, 0.0f, 0.8f);
					_smallFont->DrawString(this, role, roleOffset, x, roleY, 160, Alignment::Center, Colorf(0.62f, 0.56f, 0.34f), 0.7f * ts, 0.0f, 0.0f, 0.0f, 0.0f, 0.8f);
				}
			}
		}
	}

	void MpHUD::DrawSpectateControls(const Rectf& view, const Rectf& adjustedView, Actors::Player* player)
	{
		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);
		auto* mpPlayer = static_cast<MpPlayer*>(player);

		auto levelState = mpLevelHandler->_levelState;
		if (levelState == MpLevelHandler::LevelState::InitialUpdatePending || levelState == MpLevelHandler::LevelState::Ending ||
			levelState == MpLevelHandler::LevelState::Ended || mpLevelHandler->_console->IsVisible() || !mpLevelHandler->IsLocalPlayer(player)) {
			return;
		}

		std::int32_t playerIndex = player->GetPlayerIndex();
		if (playerIndex >= ControlScheme::MaxSupportedPlayers) {
			playerIndex = 0;
		}
		const auto& state = _spectateHud[playerIndex];
		if (state.Shown <= 0.0f) {
			return;
		}

		Input::InputDeviceType device = GetLastInputDevice(playerIndex);
		if (device == Input::InputDeviceType::Gamepad && _menuMetadata == nullptr) {
			_menuMetadata = ContentResolver::Get().RequestMetadata("UI/MainMenu"_s);
		}

		const float s = _hudScale;
		const float shown = Menu::Easing::OutCubic(state.Shown);
		const float pulse = 0.5f + 0.5f * std::sin(AnimTime * 7.0f);

		std::uint32_t followedActorId = mpLevelHandler->GetSpectateFollowActorId();
		bool isFollowing = (followedActorId != MpLevelHandler::SpectateFreeCamera);
		bool allowFreeCamera = mpLevelHandler->IsSpectateFreeCameraAllowed(player);
		SmallVector<std::uint32_t, 0> candidates;
		mpLevelHandler->CollectSpectateFollowCandidates(candidates);
		bool joinPending = mpPlayer->IsSpectateJoinPending();
		float joinProgress = (joinPending ? 1.0f : mpPlayer->GetSpectateJoinProgress());
		bool isFocusLocked = mpLevelHandler->IsSpectateFocusLocking(player);

		constexpr Colorf LabelColor = Colorf(0.46f, 0.46f, 0.46f, 0.5f);
		constexpr Colorf DisabledColor = Colorf(0.34f, 0.34f, 0.34f, 0.4f);
		constexpr Colorf JoinColor = Colorf(0.62f, 0.44f, 0.34f, 0.5f);
		constexpr Colorf JoiningColor = Colorf(0.42f, 0.5f, 0.4f, 0.5f);
		constexpr Colorf FocusColor = Colorf(0.68f, 0.40f, 0.36f, 0.5f);
		constexpr Colorf ShadowColor = Colorf(0.0f, 0.0f, 0.0f, 0.32f);

		// The frame closes in on the view while an admin keeps the camera locked onto a player
		if (state.FocusAnim > 0.0f) {
			float focusT = Menu::Easing::OutCubic(state.FocusAnim);
			float inset = std::round(4.0f * s - (1.0f - focusT) * 24.0f * s);
			float arm = std::round(18.0f * s);
			float thickness = std::max(1.0f, std::round(2.0f * s));
			Colorf frameColor = Colorf(1.0f, 0.5f, 0.35f, (0.45f + 0.25f * pulse) * focusT);
			float left = view.X + inset, top = view.Y + inset;
			float right = view.X + view.W - inset, bottom = view.Y + view.H - inset;
			for (std::int32_t corner = 0; corner < 4; corner++) {
				bool isRight = (corner & 1) != 0;
				bool isBottom = (corner & 2) != 0;
				float x = (isRight ? right - arm : left);
				float y = (isBottom ? bottom - thickness : top);
				DrawSolid(Vector2f(x, y), 64, Vector2f(arm, thickness), frameColor);
				DrawSolid(Vector2f(isRight ? right - thickness : left, isBottom ? bottom - arm : top), 64, Vector2f(thickness, arm), frameColor);
			}
		}

		struct Chip {
			PlayerAction Actions[4];
			std::int32_t ActionCount;
			StringView Label;
			Colorf Color;
			bool IsJoin;
			bool IsOptional;
			float GlyphWidth;
			float LabelWidth;
		};
		SmallVector<Chip, 5> chips;

		auto addChip = [&chips](std::initializer_list<PlayerAction> actions, StringView label, const Colorf& color, bool isJoin, bool isOptional) {
			Chip& chip = chips.emplace_back();
			chip.ActionCount = 0;
			for (PlayerAction action : actions) {
				chip.Actions[chip.ActionCount++] = action;
			}
			chip.Label = label;
			chip.Color = color;
			chip.IsJoin = isJoin;
			chip.IsOptional = isOptional;
		};

		if (isFocusLocked) {
			// TRANSLATORS: Spectator hint in multiplayer, an admin locked the camera of all spectators onto one player
			addChip({}, _("Camera locked by an admin"), FocusColor, false, false);
		} else if (isFollowing) {
			bool canSwitch = (candidates.size() > 1 || allowFreeCamera);
			// TRANSLATORS: Spectator control hint in multiplayer, switches the camera to another player
			addChip({ PlayerAction::Left, PlayerAction::Right }, _("Switch player"), canSwitch ? LabelColor : DisabledColor, false, false);
			if (allowFreeCamera) {
				// TRANSLATORS: Spectator control hint in multiplayer, stops following and lets the spectator move the camera
				addChip({ PlayerAction::Run }, _("Free camera"), LabelColor, false, false);
			}
		} else {
			if (allowFreeCamera) {
				// TRANSLATORS: Spectator control hint in multiplayer, the movement keys move the camera
				addChip({ PlayerAction::Up, PlayerAction::Left, PlayerAction::Down, PlayerAction::Right }, _("Move camera"), LabelColor, false, true);
				// TRANSLATORS: Spectator control hint in multiplayer, holding Run moves the camera faster
				addChip({ PlayerAction::Run }, _("Faster"), LabelColor, false, true);
			}
			// TRANSLATORS: Spectator control hint in multiplayer, locks the camera onto a player
			addChip({ PlayerAction::Jump }, _("Follow player"), candidates.empty() ? DisabledColor : LabelColor, false, false);
		}
		if (const auto* spectatorCamera = mpLevelHandler->GetSpectatorCamera()) {
			if (spectatorCamera->IsAvailable() && device != Input::InputDeviceType::Touch) {
				// TRANSLATORS: Spectator control hints in multiplayer for admins, the view can be zoomed
				addChip({}, device == Input::InputDeviceType::Gamepad ? _("Right stick: Zoom") : _("Wheel: Zoom"), LabelColor, false, true);
			}
		}

		StringView joinLabel;
		if (joinPending) {
			// TRANSLATORS: Spectator control hint in multiplayer, shown after the request to join the game was sent
			joinLabel = _("Joining...");
		} else if (joinProgress > 0.0f) {
			// TRANSLATORS: Spectator control hint in multiplayer, shown while the button to join the game is held
			joinLabel = _("Keep holding");
		} else {
			// TRANSLATORS: Spectator control hint in multiplayer, holding Fire joins the game
			joinLabel = _("Hold to join");
		}
		addChip({ PlayerAction::Fire }, joinLabel, JoinColor, true, false);

		// Measured first, the optional chips are left out if the bar doesn't fit and what's left is scaled down
		constexpr float LabelScale = 0.72f;
		const float glyphGap = 4.0f * s;
		const float chipGap = 14.0f * s;
		const float padding = 9.0f * s;
		float maxWidth = adjustedView.W - 16.0f * s;

		auto measureBar = [&]() {
			float width = padding * 2.0f;
			for (std::size_t i = 0; i < chips.size(); i++) {
				auto& chip = chips[i];
				chip.GlyphWidth = DrawActionBinding({ chip.Actions, (std::size_t)chip.ActionCount }, playerIndex, device, 0.0f, 0.0f, s, 0.0f);
				if (chip.IsJoin) {
					// Room for the longest of its labels, so the bar doesn't jump while the button is held
					chip.LabelWidth = 0.0f;
					for (StringView label : { _("Hold to join"), _("Keep holding"), _("Joining...") }) {
						chip.LabelWidth = std::max(chip.LabelWidth, _smallFont->MeasureString(label, LabelScale * s, 0.9f).X);
					}
				} else {
					chip.LabelWidth = _smallFont->MeasureString(chip.Label, LabelScale * s, 0.9f).X;
				}
				width += chip.GlyphWidth + (chip.GlyphWidth > 0.0f ? glyphGap : 0.0f) + chip.LabelWidth;
				if (i > 0) {
					width += chipGap;
				}
			}
			return width;
		};

		float barWidth = measureBar();
		if (barWidth > maxWidth) {
			for (std::size_t i = chips.size(); i-- > 0; ) {
				if (chips[i].IsOptional) {
					chips.erase(i);
				}
			}
			barWidth = measureBar();
		}
		float fit = (barWidth > maxWidth && barWidth > 0.0f ? maxWidth / barWidth : 1.0f);
		float bs = s * fit;
		if (fit < 1.0f) {
			barWidth = maxWidth;
		}

		// The bar slides up from the bottom edge
		const float barHeight = 20.0f * bs;
		float centerX = adjustedView.X + adjustedView.W * 0.5f;
		float barBottom = adjustedView.Y + adjustedView.H - 8.0f * s + (1.0f - shown) * 34.0f * s;
		float barY = std::round(barBottom - barHeight);
		float barX = std::round(centerX - barWidth * 0.5f);
		float barCenterY = barY + barHeight * 0.5f;

		DrawSolid(Vector2f(barX, barY), 60, Vector2f(std::round(barWidth), std::round(barHeight)), Colorf(0.0f, 0.0f, 0.0f, 0.34f * shown));
		DrawSolid(Vector2f(barX, barY), 61, Vector2f(std::round(barWidth), 1.0f), Colorf(1.0f, 1.0f, 1.0f, 0.1f * shown));

		std::int32_t charOffset = 0, charOffsetShadow = 0;
		float x = barX + padding * fit;
		for (std::size_t i = 0; i < chips.size(); i++) {
			const auto& chip = chips[i];
			if (i > 0) {
				// A dot between the chips
				DrawSolid(Vector2f(std::round(x + chipGap * fit * 0.5f - 1.0f), std::round(barCenterY - 1.0f)), 61, Vector2f(2.0f, 2.0f),
					Colorf(1.0f, 1.0f, 1.0f, 0.2f * shown));
				x += chipGap * fit;
			}

			float chipX = x;
			float glyphAlpha = shown * (chip.Color.A < 0.5f ? 0.5f : 1.0f);
			if (chip.IsJoin && joinProgress <= 0.0f) {
				// Draws the eye to the way back into the game
				glyphAlpha *= 0.8f + 0.2f * pulse;
			}
			float glyphWidth = DrawActionBinding({ chip.Actions, (std::size_t)chip.ActionCount }, playerIndex, device, x, barCenterY, bs, glyphAlpha);
			if (glyphWidth > 0.0f) {
				x += glyphWidth + glyphGap * fit;
			}

			Colorf labelColor = chip.Color;
			if (chip.IsJoin && joinProgress > 0.0f) {
				labelColor = JoiningColor;
			}
			if constexpr (Font::ShadowsEnabled) {
				_smallFont->DrawString(this, chip.Label, charOffsetShadow, x, barCenterY + 1.0f, FontShadowLayer,
					Alignment::Left, FadeFontColor(ShadowColor, shown), LabelScale * bs, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			}
			_smallFont->DrawString(this, chip.Label, charOffset, x, barCenterY, FontLayer,
				Alignment::Left, FadeFontColor(labelColor, shown), LabelScale * bs, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			x += chip.LabelWidth * fit;

			if (chip.IsJoin && joinProgress > 0.0f) {
				// The chip fills up from the left along the bottom edge of the bar
				float chipWidth = x - chipX;
				DrawSolid(Vector2f(std::round(chipX), barY + std::round(barHeight) - 2.0f), 62, Vector2f(std::round(chipWidth * joinProgress), 2.0f),
					Colorf(0.5f, 0.9f, 0.4f, 0.9f * shown));
			}
		}

		// The watched player right above the bar, slides in from the side the camera moved to
		float switchT = Menu::Easing::OutCubic(1.0f - state.SwitchAnim);
		float cardAlpha = shown * switchT;
		float cardOffsetX = std::round(state.SwitchDirection * (1.0f - switchT) * 18.0f * s);
		float cardY = barY - 6.0f * s;
		if (isFollowing) {
			StringView followedName = mpLevelHandler->GetSpectateFollowPlayerName();
			Colorf nameColor = (IsTeamGameMode(mpLevelHandler->_networkManager->GetServerConfiguration().GameMode)
				? GetTeamColor(mpLevelHandler->GetSpectateFollowPlayerTeam())
				: Font::DefaultColor);
			float nameScale = 0.8f * s;
			float nameY = cardY - 9.0f * s;
			float nameWidth = _mediumFont->MeasureString(followedName, nameScale).X;
			float nameX = centerX + cardOffsetX;

			if constexpr (Font::ShadowsEnabled) {
				_mediumFont->DrawString(this, followedName, charOffsetShadow, nameX, nameY + 2.0f, FontShadowLayer,
					Alignment::Center, FadeFontColor(ShadowColor, cardAlpha), nameScale, 0.0f, 0.0f, 0.0f, 0.0f);
			}
			_mediumFont->DrawString(this, followedName, charOffset, nameX, nameY, FontLayer,
				Alignment::Center, FadeFontColor(nameColor, cardAlpha), nameScale, 0.0f, 0.0f, 0.0f, 0.0f);

			auto watchingText = (isFocusLocked
				// TRANSLATORS: Shown in the HUD above the name of the player an admin locked the camera of all spectators onto in multiplayer
				? _("Admin spotlight")
				// TRANSLATORS: Shown in the HUD above the name of the player a spectator is watching in multiplayer
				: _("Watching"));
			_smallFont->DrawString(this, watchingText, charOffset, nameX, nameY - 20.0f * s, FontLayer,
				Alignment::Center, FadeFontColor(isFocusLocked ? FocusColor : LabelColor, cardAlpha), 0.62f * s, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);

			if (!isFocusLocked && (candidates.size() > 1 || allowFreeCamera)) {
				// The arrow on the side the camera moved to kicks out a little
				float kick = state.SwitchAnim * 6.0f * s;
				float arrowGap = nameWidth * 0.5f + 12.0f * s;
				float leftKick = (state.SwitchDirection < 0 ? kick : 0.0f);
				float rightKick = (state.SwitchDirection > 0 ? kick : 0.0f);
				Colorf arrowColor = FadeFontColor(JoinColor, shown * (0.7f + 0.3f * pulse));
				_smallFont->DrawString(this, "<"_s, charOffset, centerX - arrowGap - leftKick, nameY, FontLayer,
					Alignment::Center, arrowColor, 0.9f * s, 0.0f, 0.0f, 0.0f, 0.0f);
				_smallFont->DrawString(this, ">"_s, charOffset, centerX + arrowGap + rightKick, nameY, FontLayer,
					Alignment::Center, arrowColor, 0.9f * s, 0.0f, 0.0f, 0.0f, 0.0f);
			}
		} else {
			// TRANSLATORS: Shown in the HUD while a spectator moves the camera by hand in multiplayer
			auto freeCameraText = _("Free camera");
			_smallFont->DrawString(this, freeCameraText, charOffset, centerX + cardOffsetX, cardY - 6.0f * s, FontLayer,
				Alignment::Center, FadeFontColor(LabelColor, cardAlpha), 0.72f * s, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
		}

		// The progress of joining, in the middle of the view so it can't be missed
		if (state.JoinAnim > 0.0f) {
			float joinAlpha = Menu::Easing::OutCubic(state.JoinAnim);
			float progress = state.JoinProgress;
			float panelY = view.Y + view.H * 0.62f;
			float barW = std::round(128.0f * s);
			float barH = std::round(5.0f * s);
			float barLeft = std::round(view.X + view.W * 0.5f - barW * 0.5f);
			float barTop = std::round(panelY + 10.0f * s);

			// TRANSLATORS: Shown in the middle of the screen while a spectator holds the button to join the game in multiplayer
			auto titleText = (joinPending ? _("Joining...") : _("Joining the game"));
			float titleScale = (0.8f + 0.06f * Menu::Easing::OutBack(state.JoinAnim)) * s;
			if constexpr (Font::ShadowsEnabled) {
				_mediumFont->DrawString(this, titleText, charOffsetShadow, view.X + view.W * 0.5f, panelY + 2.0f, FontShadowLayer,
					Alignment::Center, FadeFontColor(ShadowColor, joinAlpha), titleScale, 0.0f, 0.0f, 0.0f, 0.0f);
			}
			_mediumFont->DrawString(this, titleText, charOffset, view.X + view.W * 0.5f, panelY, FontLayer,
				Alignment::Center, FadeFontColor(Font::DefaultColor, joinAlpha), titleScale, joinPending ? 0.6f : 0.0f,
				joinPending ? 0.8f : 0.0f, joinPending ? 0.8f : 0.0f, 0.4f);

			// Orange turning green as it fills, with a soft glow that pulses once it's full
			Colorf fillColor = Colorf(0.95f - 0.45f * progress, 0.55f + 0.35f * progress, 0.2f + 0.15f * progress, joinAlpha);
			DrawSolid(Vector2f(barLeft - 1.0f, barTop - 1.0f), 60, Vector2f(barW + 2.0f, barH + 2.0f), Colorf(0.0f, 0.0f, 0.0f, 0.45f * joinAlpha));
			DrawSolid(Vector2f(barLeft, barTop), 61, Vector2f(std::round(barW * progress), barH), fillColor);
			DrawSolid(Vector2f(barLeft, barTop), 62, Vector2f(std::round(barW * progress), 1.0f), Colorf(1.0f, 1.0f, 1.0f, 0.35f * joinAlpha));
			float glow = (progress >= 1.0f ? 0.25f + 0.25f * pulse : 0.12f * progress);
			DrawSolid(Vector2f(barLeft - 3.0f, barTop - 3.0f), 63, Vector2f(std::round(barW * progress) + 6.0f, barH + 6.0f),
				Colorf(fillColor.R, fillColor.G, fillColor.B, glow * joinAlpha), BlendMode::Additive);
		}
	}

	float MpHUD::DrawActionBinding(ArrayView<const PlayerAction> actions, std::int32_t playerIndex, Input::InputDeviceType device,
		float x, float centerY, float scale, float alpha)
	{
		if (actions.empty()) {
			return 0.0f;
		}

		float startX = x;
		const float gap = 2.0f * scale;

		switch (device) {
#if defined(NCINE_HAS_TOUCH_CONTROLS)
			case Input::InputDeviceType::Touch: {
				// The touch buttons themselves, the directions all share the D-pad
				AnimState icon;
				switch (actions[0]) {
					case PlayerAction::Fire: icon = Resources::TouchFire; break;
					case PlayerAction::Jump: icon = Resources::TouchJump; break;
					case PlayerAction::Run: icon = Resources::TouchRun; break;
					default: icon = Resources::TouchDpad; break;
				}
				auto* anim = _metadata->FindAnimation(icon);
				if (anim != nullptr && anim->Base != nullptr && anim->Base->TextureDiffuse != nullptr) {
					float size = std::round(15.0f * scale);
					if (alpha > 0.0f) {
						DrawTexture(*anim->Base->TextureDiffuse, Vector2f(std::round(x), std::round(centerY - size * 0.5f)), MainLayer,
							Vector2f(size, size), Vector4f(1.0f, 0.0f, 1.0f, 0.0f), Colorf(1.0f, 1.0f, 1.0f, alpha));
					}
					x += size;
				}
				break;
			}
#endif
			case Input::InputDeviceType::Gamepad: {
				if (_menuMetadata == nullptr) {
					break;
				}
				// Each direction of a stick is drawn as the same stick, it's shown once for all of them
				AnimState lastGlyph = AnimState::Default;
				for (PlayerAction action : actions) {
					MappingTarget target;
					if (!ControlScheme::FindTarget(playerIndex, action, true, target)) {
						continue;
					}
					AnimState glyph;
					if (ControlScheme::IsGamepadAxisTarget(target)) {
						bool isNegative;
						AxisName axis = ControlScheme::GetTargetAxis(target, isNegative);
						glyph = Menu::Resources::GetResourceForAxisDirection(axis, isNegative);
						if (glyph == AnimState::Default) {
							StringView axisName;
							glyph = Menu::Resources::GetResourceForAxisName(axis, axisName);
						}
					} else {
						glyph = Menu::Resources::GetResourceForButtonName(ControlScheme::GetTargetButton(target));
					}
					if (glyph == AnimState::Default || glyph == lastGlyph) {
						continue;
					}
					lastGlyph = glyph;

					const GraphicResource* res = _menuMetadata->FindAnimation(glyph);
					if (res == nullptr || res->Base == nullptr) {
						continue;
					}
					if (x > startX) {
						x += gap;
					}
					if (alpha > 0.0f) {
						DrawGraphics(res, 0, std::round(x), std::round(centerY + 1.0f), ShadowLayer, Alignment::Left, Colorf(0.0f, 0.0f, 0.0f, 0.3f * alpha), scale, scale);
						DrawGraphics(res, 0, std::round(x), std::round(centerY), MainLayer, Alignment::Left, Colorf(1.0f, 1.0f, 1.0f, alpha), scale, scale);
					}
					x += res->Base->FrameDimensions.X * scale;
				}
				break;
			}
			default: {
				for (PlayerAction action : actions) {
					MappingTarget target;
					if (!ControlScheme::FindTarget(playerIndex, action, false, target)) {
						continue;
					}
					if (x > startX) {
						x += gap;
					}
					x += DrawKeycap(ControlScheme::GetTargetKey(target), x, centerY, scale, alpha);
				}
				break;
			}
		}

		return x - startX;
	}

	float MpHUD::DrawKeycap(Keys key, float x, float centerY, float scale, float alpha)
	{
		// The arrows are drawn as such, the font has no arrow glyphs
		StringView label;
		switch (key) {
			case Keys::Left: label = "<"_s; break;
			case Keys::Right: label = ">"_s; break;
			case Keys::Up: label = "^"_s; break;
			case Keys::Down: label = "v"_s; break;
			default: label = theApplication().GetInputManager().GetKeyName(key); break;
		}
		if (label.empty()) {
			label = "?"_s;
		}

		float textScale = 0.62f * scale;
		float height = std::round(13.0f * scale);
		float width = std::round(std::max(height, _smallFont->MeasureString(label, textScale, 0.9f).X + 7.0f * scale));
		if (alpha > 0.0f) {
			Vector2f pos = Vector2f(std::round(x), std::round(centerY - height * 0.5f));
			DrawSolid(pos, MainLayer - 2, Vector2f(width, height), Colorf(1.0f, 1.0f, 1.0f, 0.15f * alpha));
			DrawSolid(Vector2f(pos.X, pos.Y + height - 1.0f), MainLayer - 1, Vector2f(width, 1.0f), Colorf(1.0f, 1.0f, 1.0f, 0.22f * alpha));

			std::int32_t charOffset = 0;
			_smallFont->DrawString(this, label, charOffset, pos.X + width * 0.5f - 2.0f, centerY - 0.5f, FontLayer,
				Alignment::Center, FadeFontColor(Colorf(0.56f, 0.56f, 0.56f, 0.5f), alpha), textScale, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
		}
		return width;
	}

	MpHUD::SpectateHudState::SpectateHudState()
		: Shown(0.0f), SwitchAnim(0.0f), JoinAnim(0.0f), JoinProgress(0.0f), FocusAnim(0.0f),
			FollowedActorId(MpLevelHandler::SpectateFreeCamera), SwitchDirection(1)
	{
	}

	void MpHUD::DrawHudText(GameModeFontType font, StringView text, float x, float y, float shadowOffsetY,
		Alignment alignment, const Colorf& color, float scale, float charSpacing,
		float angleOffset, float variance, float speed)
	{
		Font* selectedFont = (font == GameModeFontType::Medium ? _mediumFont : _smallFont);
		scale *= _hudScale;
		std::int32_t charOffsetShadow = 0, charOffset = 0;
		if constexpr (Font::ShadowsEnabled) {
			selectedFont->DrawString(this, text, charOffsetShadow, x, y + shadowOffsetY, FontShadowLayer, alignment,
				Colorf(0.0f, 0.0f, 0.0f, 0.32f), scale, angleOffset, variance, variance, speed, charSpacing, 1.0f);
		}
		selectedFont->DrawString(this, text, charOffset, x, y, FontLayer, alignment, color,
			scale, angleOffset, variance, variance, speed, charSpacing, 1.0f);
	}

	void MpHUD::DrawHudIcon(GameModeHudIcon icon, float x, float y, float shadowOffsetY,
		Alignment alignment, const Colorf& color, float scaleX, float scaleY)
	{
		scaleX *= _hudScale;
		scaleY *= _hudScale;
		AnimState state;
		switch (icon) {
			default:
			case GameModeHudIcon::Food: state = Resources::PickupFood; break;
			case GameModeHudIcon::GemRed: state = Resources::PickupGemRed; break;
			case GameModeHudIcon::GemGreen: state = Resources::PickupGemGreen; break;
		}
		DrawElement(state, -1, x, y + shadowOffsetY, ShadowLayer, alignment, Colorf(0.0f, 0.0f, 0.0f, 0.4f), scaleX, scaleY);
		DrawElement(state, -1, x, y, MainLayer, alignment, color, scaleX, scaleY);
	}

	struct PositionInRoundItem
	{
		StringView PlayerName;
		std::uint32_t PositionInRound;
		std::uint32_t PointsInRound;
		bool IsLocal;
		// The row the point differences of all the other rows are measured against - the local player normally, the
		// followed one while spectating. It's the same row as IsLocal unless a spectator is watching somebody.
		bool IsReference;
		std::uint8_t Team;
		std::uint32_t ActorID;

		PositionInRoundItem(StringView playerName, std::uint32_t position, std::uint32_t points, bool isLocal, bool isReference, std::uint8_t team, std::uint32_t actorId)
			: PlayerName(playerName), PositionInRound(position), PointsInRound(points), IsLocal(isLocal), IsReference(isReference), Team(team), ActorID(actorId) {}
	};

#if defined(WITH_DYNAMIC_SPLITSCREEN)
	const Rendering::PlayerViewport* MpHUD::GetPlayerViewport(const Actors::Player* player) const
	{
		for (const auto& viewport : static_cast<MpLevelHandler*>(_levelHandler)->_assignedViewports) {
			if (viewport->GetTargetActor() == player) {
				return viewport.get();
			}
		}
		return nullptr;
	}
#endif

	void MpHUD::DrawTargetArrow(const Rectf& view, Actors::Player* player, Vector2f targetPos, const Colorf& color)
	{
		// Nothing to point at if the target can be seen
		Rectf camera = _levelHandler->GetCameraView(player);
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		const Rendering::PlayerViewport* viewport = GetPlayerViewport(player);
		if (viewport != nullptr && viewport->IsInCell() && viewport->IsShown()) {
			// Only what is seen in the own cell
			camera = viewport->GetVisibleArea();
		}
#endif
		if (targetPos.X > camera.X + 16.0f && targetPos.X < camera.X + camera.W - 16.0f &&
			targetPos.Y > camera.Y + 16.0f && targetPos.Y < camera.Y + camera.H - 16.0f) {
			return;
		}

		// Around the player as the camera shows it, which isn't always the middle of the view
		Vector2f playerPos = player->GetPos();
		float playerX = view.X + (playerPos.X - camera.X) * (view.W / std::max(camera.W, 1.0f));
		float playerY = view.Y + (playerPos.Y - camera.Y) * (view.H / std::max(camera.H, 1.0f));
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (viewport != nullptr && viewport->IsInCell()) {
			Vector2f playerHudPos = viewport->WorldToHud(playerPos);
			playerX = playerHudPos.X;
			playerY = playerHudPos.Y;
		}
#endif
		Vector2f diff = targetPos - playerPos;
		float angle = std::atan2(diff.Y, diff.X);
		float distance = 50.0f * _hudScale;
		float x = std::round(playerX + 4.0f + std::cos(angle) * distance);
		float y = std::round(playerY - 4.0f + std::sin(angle) * distance);
		// The arrow is drawn in the color alone, the sprite has its own colors
		const GraphicResource* res = _metadata->FindAnimation(Resources::TargetArrow);
		DrawGraphics(res, 0, x, y + 2.0f, ShadowLayer, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.4f * color.A), _hudScale, _hudScale, false, angle, true);
		DrawGraphics(res, 0, x, y, MainLayer, Alignment::Center, color, _hudScale, _hudScale, false, angle, true);
	}

	void MpHUD::DrawPositionInRound(const Rectf& view, Actors::Player* player)
	{
		// The leaderboard (top 3 + local player) takes too much room in splitscreen, so it's hidden there
		if (_hudScale < 1.0f) {
			return;
		}

		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);
		const auto& serverConfig = mpLevelHandler->_networkManager->GetServerConfiguration();

		if (mpLevelHandler->_console->IsVisible()) {
			return;
		}

		char stringBuffer[32];
		std::int32_t charOffset = 0;
		std::int32_t charOffsetShadow = 0;
		SmallVector<PositionInRoundItem, 8> positions;
		std::uint32_t localPoints = UINT32_MAX;

		// A spectator has no place of its own to anchor the board on (unless it's a racer that already finished, who
		// keeps its position), so it gets a few more of the leading players instead, and the point differences are
		// measured against whoever it is watching
		bool isSpectating = (player->GetPlayerType() == PlayerType::Spectate);
		std::uint32_t followedActorId = (isSpectating ? mpLevelHandler->GetSpectateFollowActorId() : MpLevelHandler::SpectateFreeCamera);
		bool isFollowing = (followedActorId != MpLevelHandler::SpectateFreeCamera);
		std::uint32_t maxPosition = (isSpectating ? 6 : 3);

		if (mpLevelHandler->_isServer) {
			for (const auto& [peer, peerDesc] : mpLevelHandler->_networkManager->GetPeers()) {
				bool isLocal = !peerDesc->RemotePeer;
				bool isFollowed = (isFollowing && peerDesc->Player != nullptr && peerDesc->Player->GetPlayerIndex() == (std::int32_t)followedActorId);
				bool isReference = (isFollowing ? isFollowed : isLocal);
				bool isRanked = (peerDesc->PositionInRound >= 1 && peerDesc->PositionInRound <= maxPosition);
				// The local row is always kept, except for a spectator that has no position to show there anyway
				if (isRanked || isFollowed || (isLocal && (!isSpectating || peerDesc->PositionInRound >= 1))) {
					if (isReference) {
						localPoints = peerDesc->PointsInRound;
					}

					positions.emplace_back(peerDesc->PlayerName, peerDesc->PositionInRound, peerDesc->PointsInRound, isLocal, isReference, peerDesc->Team,
						peerDesc->Player != nullptr ? std::uint32_t(peerDesc->Player->GetPlayerIndex()) : UINT32_MAX);
				}
			}
		} else {
			for (const auto& pos : mpLevelHandler->_positionsInRound) {
				bool isLocal = (pos.ActorID == mpLevelHandler->_lastSpawnedActorId);
				bool isFollowed = (isFollowing && pos.ActorID == followedActorId);
				bool isReference = (isFollowing ? isFollowed : isLocal);
				bool isRanked = (pos.PositionInRound >= 1 && pos.PositionInRound <= maxPosition);
				if (isRanked || isFollowed || (isLocal && (!isSpectating || pos.PositionInRound >= 1))) {
					StringView playerName;
					std::uint8_t team = 0;
					if (isLocal) {
						auto localPeerDesc = mpLevelHandler->_networkManager->GetPeerDescriptor(LocalPeer);
						playerName = localPeerDesc->PlayerName;
						team = localPeerDesc->Team;
					} else {
						auto it = mpLevelHandler->_playerNames.find(pos.ActorID);
						if (it != mpLevelHandler->_playerNames.end()) {
							playerName = it->second.Name;
							team = it->second.Team;
						}
					}

					if (isReference) {
						localPoints = pos.PointsInRound;
					}

					positions.emplace_back(playerName, pos.PositionInRound, pos.PointsInRound, isLocal, isReference, team, pos.ActorID);
				}
			}
		}

		nCine::sort(positions.begin(), positions.end(), [](const auto& x, const auto& y) {
			std::uint32_t xPos = (x.PositionInRound > 0 ? x.PositionInRound : UINT32_MAX);
			std::uint32_t yPos = (y.PositionInRound > 0 ? y.PositionInRound : UINT32_MAX);
			return xPos < yPos;
		});

		float offset = 36.0f;
		for (std::int32_t i = 0; i < (std::int32_t)positions.size(); i++) {
			const auto& item = positions[i];
			if (item.PositionInRound > 0) {
				std::size_t length = formatInto(stringBuffer, "{}.", item.PositionInRound);
				if constexpr (Font::ShadowsEnabled) {
					_smallFont->DrawString(this, { stringBuffer, length }, charOffsetShadow, view.X + 30.0f, view.Y + offset + 1.0f, FontShadowLayer,
						Alignment::TopRight, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
				}
				_smallFont->DrawString(this, { stringBuffer, length }, charOffset, view.X + 30.0f, view.Y + offset, FontLayer,
					Alignment::TopRight, Colorf(0.4f, 0.4f, 0.4f, 1.0f), 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			} else {
				if constexpr (Font::ShadowsEnabled) {
					_smallFont->DrawString(this, "-."_s, charOffsetShadow, view.X + 30.0f, view.Y + offset + 1.0f, FontShadowLayer,
						Alignment::TopRight, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
				}
				_smallFont->DrawString(this, "-."_s, charOffset, view.X + 30.0f, view.Y + offset, FontLayer,
					Alignment::TopRight, Colorf(0.4f, 0.4f, 0.4f, 1.0f), 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			}
			// In team modes the name is tinted with the player's team color (friend/foe cue); otherwise the local
			// player's name uses the usual highlight and everyone else the default color
			Colorf nameColor;
			bool isHighlighted = (item.IsLocal || item.IsReference);
			if (IsTeamGameMode(serverConfig.GameMode)) {
				nameColor = GetTeamColor(item.Team);
				nameColor.SetAlpha(isHighlighted ? 0.9f : 0.7f);
			} else {
				nameColor = (isHighlighted ? Colorf(0.62f, 0.44f, 0.34f, 0.5f) : Font::DefaultColor);
			}
			if constexpr (Font::ShadowsEnabled) {
				_smallFont->DrawString(this, item.PlayerName, charOffsetShadow, view.X + 38.0f, view.Y + offset + 1.0f, FontShadowLayer,
					Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			}
			_smallFont->DrawString(this, item.PlayerName, charOffset, view.X + 38.0f, view.Y + offset, FontLayer,
				Alignment::TopLeft, nameColor, 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
#if defined(WITH_ANGELSCRIPT)
			if (mpLevelHandler->_scripts != nullptr && item.ActorID < UINT8_MAX) {
				// The state of a player in a game mode of a script (who carries a flag)
				float nameWidth = _smallFont->MeasureString(item.PlayerName, 0.8f, 0.9f).X;
				mpLevelHandler->_scripts->DrawPlayerIcon(this, item.ActorID, item.IsLocal, view.X + 41.0f + nameWidth, view.Y + offset - 1.0f, MainLayer);
			}
#endif

			// Nothing to compare against while a spectator flies the camera around on its own
			std::int64_t pointsDiff = 0;
			if (!item.IsReference && localPoints != UINT32_MAX) {
				pointsDiff = (std::int64_t)item.PointsInRound - (std::int64_t)localPoints;
				if (serverConfig.GameMode == MpGameMode::Race || serverConfig.GameMode == MpGameMode::TeamRace) {
					pointsDiff = -pointsDiff / 16;
				}
			}
			// A zero difference says nothing, and it's what every pair of racers who already finished shows - their
			// points are just the finishing order, so the difference never reaches a whole step of the distance
			if (pointsDiff != 0) {
				Vector2f playerNameSize = _smallFont->MeasureString(item.PlayerName, 0.8f, 0.9f);

				std::size_t length = 0;
				stringBuffer[length++] = (pointsDiff < 0 ? '-' : '+');
				if (std::abs(pointsDiff) > 30000) {
					length += copyStringFirst(&stringBuffer[length], sizeof(stringBuffer) - length, "\u221E");
				} else {
					length += formatInto({ &stringBuffer[length], sizeof(stringBuffer) - length }, "{}", std::abs(pointsDiff));
				}
				
				if constexpr (Font::ShadowsEnabled) {
					_smallFont->DrawString(this, { stringBuffer, length }, charOffsetShadow, view.X + std::max(130.0f, playerNameSize.X + 48.0f), view.Y + offset + 1.0f, FontShadowLayer,
						Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
				}
				_smallFont->DrawString(this, { stringBuffer, length }, charOffset, view.X + std::max(130.0f, playerNameSize.X + 48.0f), view.Y + offset, FontLayer,
					Alignment::TopLeft, pointsDiff > 0 ? Colorf(0.45f, 0.27f, 0.22f, 0.5f) : Colorf(0.2f, 0.45f, 0.2f, 0.5f),
					0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			}

			offset += 16.0f;
		}
	}

	void MpHUD::DrawRoundResults()
	{
		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);
		if (mpLevelHandler->_levelState != MpLevelHandler::LevelState::Ending) {
			return;
		}

		const auto& results = mpLevelHandler->GetRoundResults();
		if (results.empty() || mpLevelHandler->_console->IsVisible()) {
			return;
		}

		const auto& serverConfig = mpLevelHandler->_networkManager->GetServerConfiguration();
		MpGameMode gameMode = serverConfig.GameMode;
		bool isRace = (gameMode == MpGameMode::Race || gameMode == MpGameMode::TeamRace);
		bool teamMode = IsTeamGameMode(gameMode);

		// What the right-hand column of the board shows, a mode with its own score names it
		StringView scoreLabel;
		auto* activeMode = mpLevelHandler->GetActiveGameMode();
		StringView modeLabel = (activeMode != nullptr ? activeMode->GetScoreboardLabel() : StringView{});
		if (!modeLabel.empty()) {
			scoreLabel = modeLabel;
		} else switch (gameMode) {
			case MpGameMode::Race:
			// TRANSLATORS: Column header in the final standings shown at the end of a multiplayer round (race finishing time), keep it short
			case MpGameMode::TeamRace: scoreLabel = _("Time"); break;
			case MpGameMode::TreasureHunt:
			// TRANSLATORS: Column header in the final standings shown at the end of a multiplayer round (amount of treasure collected), keep it short
			case MpGameMode::TeamTreasureHunt: scoreLabel = _("Treasure"); break;
			// TRANSLATORS: Column header in the final standings shown at the end of a multiplayer round (number of kills), keep it short
			default: scoreLabel = _("Kills"); break;
		}

		constexpr float RowHeight = 17.0f;
		constexpr float TitleHeight = 38.0f;	// Title row, measured from the top of the content box
		constexpr float LabelHeight = 18.0f;	// Column label row, right above the first result
		constexpr float TeamGap = 8.0f;			// Space between the team rows and the column label row

		// In team modes the teams come first, ordered by their score
		std::uint8_t teamOrder[MaxTeamCount];
		std::uint8_t teamCount = 0;
		if (teamMode) {
			teamCount = (std::uint8_t)std::min<std::size_t>(mpLevelHandler->_teamScores.size(), MaxTeamCount);
			for (std::uint8_t team = 0; team < teamCount; team++) {
				teamOrder[team] = team;
			}
			std::stable_sort(teamOrder, teamOrder + teamCount, [mpLevelHandler](std::uint8_t a, std::uint8_t b) {
				return (mpLevelHandler->_teamScores[a] > mpLevelHandler->_teamScores[b]);
			});
			if (teamCount < 2) {
				teamCount = 0;
			}
		}
		float teamsHeight = (teamCount > 0 ? teamCount * RowHeight + TeamGap : 0.0f);

		// The whole screen is dimmed (the round is over, there is nothing left to look at behind it). It goes below
		// the level text layer, so the "Winner is ..." alert at the top of the screen stays readable over it.
		DrawSolid(Vector2f::Zero, 40, Vector2f((float)ViewSize.X, (float)ViewSize.Y), Colorf(0.0f, 0.0f, 0.0f, 0.55f));

		// The dimming covers the whole screen, but the board itself is text to read, so it is centred on and
		// bounded by the safe area
		Rectf safeView = GetSafeView();
		float boxWidth = std::min(272.0f, safeView.W - 40.0f);
		float boxHeight = TitleHeight + teamsHeight + LabelHeight + (float)results.size() * RowHeight;
		float boxX = safeView.X + safeView.W * 0.5f - boxWidth * 0.5f;
		float boxY = safeView.Y + safeView.H * 0.5f - boxHeight * 0.5f;

		char stringBuffer[48];
		std::int32_t charOffset = 0, charOffsetShadow = 0;

		// The board sits on a dimmed screen, so the text is toned down from the default (which is as bright as the
		// font gets): the title is the anchor, the rows a step below it, the secondary bits dimmer still
		constexpr Colorf titleColor = Font::DefaultColor;
		constexpr Colorf rowColor = Font::DefaultColor;
		constexpr Colorf SecondaryColor = Colorf(0.42f, 0.42f, 0.42f, 0.5f);

		// TRANSLATORS: Title of the results board shown at the end of a multiplayer round
		auto title = _("Final standings");
		if constexpr (Font::ShadowsEnabled) {
			_mediumFont->DrawString(this, title, charOffsetShadow, boxX + boxWidth * 0.5f, boxY + 2.0f, FontShadowLayer,
				Alignment::Top, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);
		}
		_mediumFont->DrawString(this, title, charOffset, boxX + boxWidth * 0.5f, boxY, FontLayer + 20,
			Alignment::Top, titleColor, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);

		const float rankX = boxX + 26.0f;
		const float nameX = boxX + 36.0f;
		const float scoreX = boxX + boxWidth - 14.0f;

		float y = boxY + TitleHeight;
		for (std::uint8_t i = 0; i < teamCount; i++) {
			std::uint8_t team = teamOrder[i];
			// TRANSLATORS: Row of a team in the final standings shown at the end of a multiplayer round, {} is the team color name in English (Blue, Red, Green or Yellow)
			String teamName = _f("{} team", GetTeamName(team));
			std::size_t length = formatInto(stringBuffer, "{}", mpLevelHandler->_teamScores[team]);
			Colorf teamColor = GetTeamColor(team);
			if constexpr (Font::ShadowsEnabled) {
				_smallFont->DrawString(this, teamName, charOffsetShadow, nameX, y + 1.0f, FontShadowLayer,
					Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.9f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
				_smallFont->DrawString(this, { stringBuffer, length }, charOffsetShadow, scoreX, y + 1.0f, FontShadowLayer,
					Alignment::TopRight, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.9f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			}
			_smallFont->DrawString(this, teamName, charOffset, nameX, y, FontLayer + 20,
				Alignment::TopLeft, teamColor, 0.9f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			_smallFont->DrawString(this, { stringBuffer, length }, charOffset, scoreX, y, FontLayer + 20,
				Alignment::TopRight, teamColor, 0.9f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			y += RowHeight;
		}
		if (teamCount > 0) {
			y += TeamGap;
		}

		_smallFont->DrawString(this, scoreLabel, charOffset, scoreX, y, FontLayer + 20,
			Alignment::TopRight, SecondaryColor, 0.7f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);

		y += LabelHeight;
		for (const auto& result : results) {
			std::size_t length = formatInto(stringBuffer, "{}.", result.Position);
			if constexpr (Font::ShadowsEnabled) {
				_smallFont->DrawString(this, { stringBuffer, length }, charOffsetShadow, rankX, y + 1.0f, FontShadowLayer,
					Alignment::TopRight, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			}
			_smallFont->DrawString(this, { stringBuffer, length }, charOffset, rankX, y, FontLayer + 20,
				Alignment::TopRight, Colorf(0.4f, 0.4f, 0.4f, 1.0f), 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);

			// In team modes the name is tinted with the player's team color; otherwise the local player's name uses
			// the usual highlight and everyone else the default color
			Colorf nameColor;
			if (teamMode) {
				nameColor = GetTeamColor(result.Team);
				nameColor.SetAlpha(result.IsLocal ? 0.9f : 0.7f);
			} else {
				nameColor = (result.IsLocal ? Colorf(0.62f, 0.44f, 0.34f, 0.5f) : rowColor);
			}
			if constexpr (Font::ShadowsEnabled) {
				_smallFont->DrawString(this, result.Name, charOffsetShadow, nameX, y + 1.0f, FontShadowLayer,
					Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			}
			_smallFont->DrawString(this, result.Name, charOffset, nameX, y, FontLayer + 20,
				Alignment::TopLeft, nameColor, 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);

			if (isRace) {
				if (result.Finished) {
					std::int32_t minutes = (std::int32_t)(result.TimeSecs / 60);
					std::int32_t seconds = (std::int32_t)fmod(result.TimeSecs, 60);
					std::int32_t hundredths = (std::int32_t)(fmod(result.TimeSecs, 1) * 100);
					length = formatInto(stringBuffer, "{}:{:.2}:{:.2}", minutes, seconds, hundredths);
				} else {
					// Players that didn't complete the race are listed with the laps they managed instead of a time
					length = formatInto(stringBuffer, "{}/{}", result.Score, mpLevelHandler->GetTotalLaps());
				}
			} else if (!modeLabel.empty() || gameMode == MpGameMode::TreasureHunt || gameMode == MpGameMode::TeamTreasureHunt) {
				length = formatInto(stringBuffer, "{}", result.Score);
			} else {
				// Kills and deaths
				length = formatInto(stringBuffer, "{}/{}", result.Score, result.Extra);
			}

			// A player that didn't finish the race shows laps instead of a time, dimmed like the other secondary info
			Colorf scoreColor = (result.Finished || !isRace ? rowColor : SecondaryColor);
			if constexpr (Font::ShadowsEnabled) {
				_smallFont->DrawString(this, { stringBuffer, length }, charOffsetShadow, scoreX, y + 1.0f, FontShadowLayer,
					Alignment::TopRight, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			}
			_smallFont->DrawString(this, { stringBuffer, length }, charOffset, scoreX, y, FontLayer + 20,
				Alignment::TopRight, scoreColor, 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);

			y += RowHeight;
		}
	}

	bool MpHUD::IsMinimapShown() const
	{
		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);
		// On the server the checkpoints always exist (used for ranking), so honor AllowMinimap here too; clients
		// only receive them when the server allows the minimap, so the other checks already cover it
		return (PreferencesCache::ShowMinimap && mpLevelHandler->_orderedRaceCheckpoints.size() >= 2 &&
			(!mpLevelHandler->_isServer || mpLevelHandler->IsMinimapAllowed()));
	}

	Vector2f MpHUD::GetMinimapSize(Vector2f sizeReference) const
	{
		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);
		constexpr float TS = (float)Tiles::TileSet::DefaultTileSize;
		const float spanX = std::max(1.0f, (mpLevelHandler->_minimapBoundsMax.X + 1) * TS - mpLevelHandler->_minimapBoundsMin.X * TS);
		const float spanY = std::max(1.0f, (mpLevelHandler->_minimapBoundsMax.Y + 1) * TS - mpLevelHandler->_minimapBoundsMin.Y * TS);

		// The box matches the track's aspect ratio (so it isn't squished/cropped) and grows for bigger levels,
		// capped to a fraction of the screen
		const float aspect = spanX / spanY;
		const float maxW = std::min(sizeReference.X * 0.32f, 180.0f), maxH = std::min(sizeReference.Y * 0.38f, 132.0f);
		const float minBoxW = 68.0f, minBoxH = 52.0f;
		float boxW, boxH;
		if (maxW / maxH > aspect) {
			boxH = maxH;
			boxW = maxH * aspect;
		} else {
			boxW = maxW;
			boxH = maxW / aspect;
		}
		return Vector2f(std::max(boxW, minBoxW), std::max(boxH, minBoxH));
	}

#if defined(WITH_DYNAMIC_SPLITSCREEN)
	bool MpHUD::HasSharedElements(const Rendering::PlayerViewport& viewport) const
	{
		// The first one who plays, somebody who only watches has another minimap
		const Rendering::PlayerViewport* first = nullptr;
		for (const auto& otherViewport : static_cast<MpLevelHandler*>(_levelHandler)->_assignedViewports) {
			auto* player = runtime_cast<Actors::Player>(otherViewport->GetTargetActor());
			if (player == nullptr) {
				continue;
			}
			if (player->GetPlayerType() != PlayerType::Spectate) {
				return (otherViewport.get() == &viewport);
			}
			if (first == nullptr) {
				first = otherViewport.get();
			}
		}
		return (first == &viewport);
	}

	void MpHUD::GetSharedElementAreas(ArrayView<Rectf> areas)
	{
		HUD::GetSharedElementAreas(areas);

		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);
		if (mpLevelHandler->_levelState != MpLevelHandler::LevelState::Running) {
			return;
		}

		const Vector2i viewSize = _levelHandler->GetViewSize();
		Rectf view = PreferencesCache::ApplySafeArea(Rectf(0.0f, 0.0f, (float)viewSize.X, (float)viewSize.Y), viewSize);
		view.Intersect(_levelHandler->GetHudGameArea());

		// Scores of teams in the middle of the top edge, with the second line some of the modes have below them
		const MpGameMode gameMode = mpLevelHandler->_networkManager->GetServerConfiguration().GameMode;
		const std::size_t teamCount = mpLevelHandler->_teamScores.size();
		if (IsTeamGameMode(gameMode) && teamCount >= 2) {
			float width = TeamScoreSpacing * SplitscreenHudScale * (teamCount - 1) + 64.0f;
			if (gameMode == MpGameMode::Domination) {
				width = std::max(width, mpLevelHandler->_gameModeObjects.size() * 10.0f + 80.0f);
			}
			areas[0] = Rectf(view.X + (view.W - width) * 0.5f, view.Y, width, 40.0f);
		}
		if (IsMinimapShown()) {
			// Below the hearts, which are usually in the same corner
			const Vector2f size = GetMinimapSize(_levelHandler->GetHudGameArea().GetSize() * 0.5f) + Vector2f(MinimapMargin * 2.0f, MinimapMargin);
			bool hasHearts = false;
			for (auto* player : mpLevelHandler->GetPlayers()) {
				hasHearts |= (!PreferencesCache::EnableReforgedHUD && player->GetHealth() < 32);
			}
			float top = (hasHearts ? 24.0f : 0.0f);
			const auto& viewports = mpLevelHandler->_assignedViewports;
			if (!PreferencesCache::AdaptiveHud && !viewports.empty() && HasPlacedElements(*viewports[0])) {
				// Below everything the second player has in the same corner
				for (auto* player : mpLevelHandler->GetPlayers()) {
					if (player->GetPlayerIndex() == 1) {
						Vector2f sizes[Rendering::SplitscreenHud::ElementCount];
						GetElementSizes(player, arrayView(sizes));
						top = Rendering::SplitscreenHud::GetCornerSize(arrayView(sizes)).Y + 2.0f;
					}
				}
			}
			areas[1] = Rectf(view.X + view.W - size.X, view.Y + top, size.X, size.Y);
		}
	}

	void MpHUD::GetElementSizes(Actors::Player* player, ArrayView<Vector2f> sizes)
	{
		using Rendering::HudElement;

		HUD::GetElementSizes(player, sizes);
		if (player->GetPlayerType() == PlayerType::Spectate) {
			return;
		}

		// As large as it can get, so it doesn't move with every point; everything is drawn in the scale for splitscreen
		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);
		const MpGameMode gameMode = mpLevelHandler->_networkManager->GetServerConfiguration().GameMode;
		Vector2f& score = sizes[(std::int32_t)HudElement::Score];
		if (mpLevelHandler->_levelState == MpLevelHandler::LevelState::PreGame || mpLevelHandler->_levelState == MpLevelHandler::LevelState::WaitingForMinPlayers) {
			score = Vector2f(220.0f, 36.0f);
		} else if (gameMode == MpGameMode::Race || gameMode == MpGameMode::TeamRace) {
			score = Vector2f(mpLevelHandler->_overtimeStarted ? 250.0f : 160.0f, 28.0f);
		} else if (gameMode == MpGameMode::CaptureTheFlag || gameMode == MpGameMode::Domination) {
			// Only the scores of teams, which are shown once for everybody
			score = Vector2f::Zero;
		} else if (gameMode != MpGameMode::Cooperation) {
			score = Vector2f(150.0f, 44.0f);
		}
	}
#endif

	void MpHUD::DrawMinimap(const Rectf& view, Actors::Player* player)
	{
		auto* mpLevelHandler = static_cast<MpLevelHandler*>(_levelHandler);

		// A local game doesn't trace the track while the minimap is hidden (see MpLevelHandler::IsTrackNeeded()), so
		// it's done the first time it's shown
		if (mpLevelHandler->_isLocalSession && PreferencesCache::ShowMinimap && !mpLevelHandler->_trackCheckpointsBuilt &&
			mpLevelHandler->IsTrackNeeded()) {
			mpLevelHandler->BuildTrackCheckpoints();
		}

		if (!IsMinimapShown() || mpLevelHandler->_console->IsVisible()) {
			return;
		}
		const auto& checkpoints = mpLevelHandler->_orderedRaceCheckpoints;

		Vector2f sizeReference = view.GetSize();
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		const auto* viewport = GetPlayerViewport(player);
		const bool isInCell = (viewport != nullptr && viewport->IsInCell());
		if (isInCell) {
			if (!HasSharedElements(*viewport)) {
				// One is enough for everybody
				return;
			}
			sizeReference = _levelHandler->GetHudGameArea().GetSize() * 0.5f;
		}
#endif

		constexpr float TS = (float)Tiles::TileSet::DefaultTileSize;
		constexpr float Margin = MinimapMargin, Pad = 5.0f;

		// The track extent (in world pixels) is the area players can reach, computed server-side and synced
		const Vector2f mn(mpLevelHandler->_minimapBoundsMin.X * TS, mpLevelHandler->_minimapBoundsMin.Y * TS);
		const Vector2f mx((mpLevelHandler->_minimapBoundsMax.X + 1) * TS, (mpLevelHandler->_minimapBoundsMax.Y + 1) * TS);
		const float spanX = std::max(1.0f, mx.X - mn.X), spanY = std::max(1.0f, mx.Y - mn.Y);

		const Vector2f boxSize = GetMinimapSize(sizeReference);
		const float boxW = boxSize.X, boxH = boxSize.Y;

		// While spectating the highlight follows the camera - it marks whoever is being watched, and the free camera
		// gets a marker of its own instead of a player dot, so it doesn't read as another player on the track
		bool isSpectating = (player->GetPlayerType() == PlayerType::Spectate);

		float boxX = view.X + view.W - boxW - Margin;
		float boxY = view.Y + Margin;
		// The legacy HUD draws the health hearts in the same corner (see HUD::OnDrawHealth()), so the minimap goes
		// underneath them instead. Race modes have unlimited health, which draws no hearts.
		if (!PreferencesCache::EnableReforgedHUD && !isSpectating && player->GetHealth() < 32) {
			boxY += 16.0f;
		}
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (isInCell) {
			// The players make room for it there, whatever cell it is in
			Rectf areas[Rendering::SplitscreenHud::MaxSharedAreas];
			GetSharedElementAreas(arrayView(areas));
			boxX = areas[1].X + Margin;
			boxY = areas[1].Y + (areas[1].H - boxH) * 0.5f;
		}
#endif

#if defined(NCINE_HAS_TOUCH_CONTROLS)
		// When the on-screen touch pause button is visible and would overlap the minimap's default top-right
		// position, tuck the minimap to the left of it; otherwise leave it where it is
		Rectf pauseRect;
		if (GetTouchPauseButtonRect(pauseRect)) {
			bool overlaps = (pauseRect.X < boxX + boxW && pauseRect.X + pauseRect.W > boxX &&
							 pauseRect.Y < boxY + boxH && pauseRect.Y + pauseRect.H > boxY);
			if (overlaps) {
				boxX = std::max(view.X + Margin, pauseRect.X - boxW - Margin);
			}
		}
#endif

		const float innerW = boxW - 2.0f * Pad, innerH = boxH - 2.0f * Pad;
		const float scale = std::min(innerW / spanX, innerH / spanY);
		const Vector2f drawnSize(spanX * scale, spanY * scale);
		// Where the track starts inside the box, computed apart from where the box is: the cached track textures are
		// keyed by its exact bits, and subtracting the box position back out of a screen-space origin rounds differently
		// for each splitscreen viewport, so the viewports kept invalidating each other's textures (rasterizing the track
		// twice a frame cost 73 ms on the GameCube)
		const Vector2f localOrigin(Pad + (innerW - drawnSize.X) * 0.5f, Pad + (innerH - drawnSize.Y) * 0.5f);
		const Vector2f origin(boxX + localOrigin.X, boxY + localOrigin.Y);

		auto toMinimap = [&](Vector2f world) -> Vector2f {
			return Vector2f(origin.X + (world.X - mn.X) * scale, origin.Y + (world.Y - mn.Y) * scale);
		};
		auto clampToBox = [&](Vector2f p) -> Vector2f {
			return Vector2f(std::min(std::max(p.X, boxX + Pad), boxX + boxW - Pad),
							std::min(std::max(p.Y, boxY + Pad), boxY + boxH - Pad));
		};

		// Smoothed thick track line drawn as a triangle-strip mesh, with a drop shadow underneath (no background panel)
		RefreshMinimapTrack(mpLevelHandler);

		const Colorf trackColor(0.95f, 0.96f, 1.0f, 0.9f);
		const Colorf shadowColor(0.0f, 0.0f, 0.0f, 0.45f);
#if !defined(RHI_CAP_SHADERS)
		// The direct tier draws the track from textures rasterized once (see RefreshMinimapTrackTextures()): two
		// sprites a frame, the line and its thicker, offset shadow - the same thicknesses as the mesh strip uses,
		// so the shadow shows as the dark rim around the line here too. The textures are in box coordinates, so a
		// box that merely moves (the touch pause button pushing it aside) keeps them.
		{
			const std::int32_t texWidth = (std::int32_t)std::ceil(boxW);
			const std::int32_t texHeight = (std::int32_t)std::ceil(boxH);
			RefreshMinimapTrackTextures(texWidth, texHeight, localOrigin, mn, scale, 1.8f, 2.6f);
			if (_minimapTrackTexture != nullptr && _minimapTrackShadowTexture != nullptr) {
				Vector2f boxPos(boxX, boxY);
				Vector2f texSize((float)texWidth, (float)texHeight);
				DrawTexture(*_minimapTrackShadowTexture, boxPos + Vector2f(0.8f, 1.0f), ShadowLayer, texSize, Vector4f(1.0f, 0.0f, 1.0f, 0.0f), shadowColor);
				DrawTexture(*_minimapTrackTexture, boxPos, MainLayer, texSize, Vector4f(1.0f, 0.0f, 1.0f, 0.0f), trackColor);
			}
		}
#else
		SmallVector<Vector2f, 0> screenPts;
		for (std::int32_t r = 0; r + 1 < (std::int32_t)_minimapRunOffsets.size(); r++) {
			std::int32_t a = _minimapRunOffsets[r], b = _minimapRunOffsets[r + 1];
			if (b - a < 2) {
				continue;
			}
			screenPts.clear();
			for (std::int32_t k = a; k < b; k++) {
				screenPts.push_back(toMinimap(Vector2f(_minimapPoints[k].X * TS, _minimapPoints[k].Y * TS)));
			}
			DrawMinimapTrackLine(&screenPts[0], (std::int32_t)screenPts.size(), Vector2f(0.8f, 1.0f), 2.6f, ShadowLayer, shadowColor);
			DrawMinimapTrackLine(&screenPts[0], (std::int32_t)screenPts.size(), Vector2f(0.0f, 0.0f), 1.8f, MainLayer, trackColor);
		}
#endif

		// Start/finish markers (warp "Set Lap" tiles)
		for (const auto& m : mpLevelHandler->_raceStartMarkers) {
			Vector2f p = clampToBox(toMinimap(Vector2f(m.X * TS, m.Y * TS)));
			DrawSolid(Vector2f(p.X - 2.5f, p.Y - 2.5f), MainLayer + 5, Vector2f(5.0f, 5.0f), Colorf(0.0f, 0.0f, 0.0f, 0.5f));
			DrawSolid(Vector2f(p.X - 1.5f, p.Y - 1.5f), MainLayer + 7, Vector2f(3.0f, 3.0f), Colorf(1.0f, 0.92f, 0.4f, 1.0f));
		}

		// Player dots in distinct colors; local player highlighted
		static const Colorf DotPalette[] = {
			Colorf(0.95f, 0.30f, 0.30f), Colorf(0.30f, 0.55f, 0.95f), Colorf(0.35f, 0.85f, 0.40f), Colorf(0.95f, 0.80f, 0.25f),
			Colorf(0.80f, 0.40f, 0.90f), Colorf(0.30f, 0.85f, 0.85f), Colorf(0.95f, 0.55f, 0.25f), Colorf(0.70f, 0.70f, 0.70f)
		};
		constexpr std::int32_t DotPaletteCount = (std::int32_t)(sizeof(DotPalette) / sizeof(DotPalette[0]));

		bool teamMode = IsTeamGameMode(mpLevelHandler->_networkManager->GetServerConfiguration().GameMode);

		const auto getLocalColor = [&](PlayerType type) {
#if defined(WITH_DYNAMIC_SPLITSCREEN)
			if (isInCell) {
				// All players of this screen are in the same minimap, so they have to be told apart
				switch (type) {
					case PlayerType::Jazz: return Colorf(0.45f, 0.95f, 0.40f);
					case PlayerType::Spaz: return Colorf(1.0f, 0.35f, 0.30f);
					case PlayerType::Lori: return Colorf(1.0f, 0.88f, 0.25f);
					default: break;
				}
			}
#endif
			return Colorf(0.9f, 1.0f, 1.0f, 1.0f);
		};

		auto drawPlayerDot = [&](Vector2f worldPos, std::uint32_t id, bool isLocal, std::uint8_t team, PlayerType type = PlayerType::None) {
			Vector2f p = clampToBox(toMinimap(worldPos));
			float s = (isLocal ? 3.0f : 2.0f);
			Colorf color;
			if (teamMode) {
				// Color by team; the local player stays slightly brighter to stand out
				color = GetTeamColor(team);
				if (isLocal) {
					color = Colorf(std::min(1.0f, color.R + 0.25f), std::min(1.0f, color.G + 0.25f), std::min(1.0f, color.B + 0.25f), 1.0f);
				}
			} else {
				color = (isLocal ? getLocalColor(type) : DotPalette[id % DotPaletteCount]);
			}
			DrawSolid(Vector2f(p.X - s * 0.5f - 1.0f, p.Y - s * 0.5f - 1.0f), MainLayer + 10, Vector2f(s + 2.0f, s + 2.0f), Colorf(0.0f, 0.0f, 0.0f, 0.7f));
			DrawSolid(Vector2f(p.X - s * 0.5f, p.Y - s * 0.5f), MainLayer + 12, Vector2f(s, s), color);
		};

		std::uint32_t followedActorId = (isSpectating ? mpLevelHandler->GetSpectateFollowActorId() : MpLevelHandler::SpectateFreeCamera);

		auto drawCameraMarker = [&](Vector2f worldPos) {
			Vector2f p = clampToBox(toMinimap(worldPos));
			DrawSolid(Vector2f(p.X - 3.0f, p.Y - 3.0f), MainLayer + 10, Vector2f(6.0f, 6.0f), Colorf(0.0f, 0.0f, 0.0f, 0.5f));
			DrawSolid(Vector2f(p.X - 2.0f, p.Y - 2.0f), MainLayer + 12, Vector2f(4.0f, 4.0f), Colorf(0.9f, 1.0f, 1.0f, 0.45f));
			DrawSolid(Vector2f(p.X - 1.0f, p.Y - 1.0f), MainLayer + 14, Vector2f(2.0f, 2.0f), Colorf(0.0f, 0.0f, 0.0f, 0.5f));
		};

		if (mpLevelHandler->_isServer) {
			for (auto& [peer, peerDesc] : mpLevelHandler->_networkManager->GetPeers()) {
				// A spectator's position is just its camera (and a race finisher's is wherever they crossed the
				// line), so they are not on the track anymore and don't belong on the minimap
				if (peerDesc->Player == nullptr || peerDesc->IsSpectating != SpectateMode::None) {
					continue;
				}
				std::uint32_t actorId = (std::uint32_t)peerDesc->Player->GetPlayerIndex();
				bool isHighlighted = (isSpectating ? (actorId == followedActorId) : !peerDesc->RemotePeer);
				drawPlayerDot(peerDesc->Player->GetPos(), actorId, isHighlighted, peerDesc->Team, peerDesc->Player->GetPlayerType());
			}
		} else {
			// Local player is the currently viewed one
			std::uint8_t localTeam = 0;
			if (auto localPeerDesc = mpLevelHandler->_networkManager->GetPeerDescriptor(LocalPeer)) {
				localTeam = localPeerDesc->Team;
			}
			if (!isSpectating) {
				drawPlayerDot(player->GetPos(), mpLevelHandler->_lastSpawnedActorId, true, localTeam);
			}

			for (auto& [actorId, playerName] : mpLevelHandler->_playerNames) {
				if (actorId == mpLevelHandler->_lastSpawnedActorId || playerName.IsSpectating) {
					continue;
				}
				auto it = mpLevelHandler->_remoteActors.find(actorId);
				if (it != mpLevelHandler->_remoteActors.end()) {
					auto dotIt = _minimapDots.find(actorId);
					Vector2f pos = (dotIt != _minimapDots.end() ? dotIt->second.Pos : it->second->GetPos());
					drawPlayerDot(pos, actorId, isSpectating && actorId == followedActorId, playerName.Team);
				}
			}
		}

		if (isSpectating && followedActorId == MpLevelHandler::SpectateFreeCamera) {
			drawCameraMarker(player->GetPos());
		}
	}

	void MpHUD::RefreshMinimapTrack(Jazz2::Multiplayer::MpLevelHandler* mpLevelHandler)
	{
		const auto& checkpoints = mpLevelHandler->_orderedRaceCheckpoints;

		// A cheap key that changes whenever the checkpoint set changes (level load or game-mode switch), so the
		// (relatively expensive) smoothing is done once rather than every frame
		std::uint32_t key = (std::uint32_t)checkpoints.size();
		if (!checkpoints.empty()) {
			const auto& f = checkpoints[0];
			const auto& l = checkpoints[checkpoints.size() - 1];
			key = key * 2654435761u + (std::uint32_t)((f.Tile.X * 73856093) ^ (f.Tile.Y * 19349663) ^ f.Order);
			key = key * 2654435761u + (std::uint32_t)((l.Tile.X * 83492791) ^ (l.Tile.Y * 19349663) ^ l.Order);
		}
		if (key == _minimapCacheKey && !_minimapRunOffsets.empty()) {
			return;
		}
		_minimapCacheKey = key;
		_minimapPoints.clear();
		_minimapRunOffsets.clear();

		constexpr std::int32_t Subdivisions = 6;
		constexpr std::int32_t MaxPoints = 1024;

		// Split the ordered checkpoints into runs (broken where the group changes or the order isn't consecutive)
		// and smooth each run with a Catmull-Rom spline
		std::size_t i = 0;
		while (i < checkpoints.size()) {
			std::size_t j = i + 1;
			while (j < checkpoints.size()
				&& checkpoints[j].Group == checkpoints[j - 1].Group
				&& checkpoints[j].Order == checkpoints[j - 1].Order + 1) {
				j++;
			}

			std::int32_t runLen = (std::int32_t)(j - i);
			if (runLen >= 2) {
				// Simplify the run's control points first: drop points closer than MinSpacing tiles to the last kept
				// one so small wiggles merge into a smoother curve (first and last points are always kept)
				constexpr float MinSpacingSq = 3.0f * 3.0f;
				SmallVector<Vector2f, 0> ctrl;
				ctrl.push_back(Vector2f((float)checkpoints[i].Tile.X, (float)checkpoints[i].Tile.Y));
				for (std::int32_t s = 1; s < runLen - 1; s++) {
					Vector2f p((float)checkpoints[i + s].Tile.X, (float)checkpoints[i + s].Tile.Y);
					Vector2f last = ctrl[ctrl.size() - 1];
					float dx = p.X - last.X, dy = p.Y - last.Y;
					if (dx * dx + dy * dy >= MinSpacingSq) {
						ctrl.push_back(p);
					}
				}
				ctrl.push_back(Vector2f((float)checkpoints[j - 1].Tile.X, (float)checkpoints[j - 1].Tile.Y));

				if (ctrl.size() >= 2) {
					_minimapRunOffsets.push_back((std::int32_t)_minimapPoints.size());
					Rendering::PolylineRenderer::SmoothCatmullRom(ctrl, Subdivisions, _minimapPoints, MaxPoints);
				}
			}

			i = j;
		}
		_minimapRunOffsets.push_back((std::int32_t)_minimapPoints.size());
	}

	void MpHUD::DrawMinimapTrackLine(const Vector2f* points, std::int32_t count, Vector2f offset, float halfThickness, std::uint16_t z, const Colorf& color)
	{
		if (RenderCommand* command = _minimapLine.Draw(ArrayView<const Vector2f>(points, std::size_t(count)), offset, halfThickness, z, color)) {
			DrawRenderCommand(command);
		}
	}

	void MpHUD::RefreshMinimapTrackTextures(std::int32_t boxWidth, std::int32_t boxHeight, Vector2f localOrigin, Vector2f worldMin, float scale, float lineHalfThickness, float shadowHalfThickness)
	{
		if (boxWidth <= 0 || boxHeight <= 0 || _minimapRunOffsets.size() < 2) {
			return;
		}

		// Everything the raster depends on, folded into one key: the track (its own cache key), the box size
		// and the projection into it. A change of any of them is rare - a level load, a view size change.
		std::uint32_t key = _minimapCacheKey;
		auto fold = [&key](std::uint32_t value) { key = key * 2654435761u + value; };
		fold((std::uint32_t)boxWidth); fold((std::uint32_t)boxHeight);
		std::uint32_t bits;
		std::memcpy(&bits, &scale, sizeof(bits)); fold(bits);
		std::memcpy(&bits, &localOrigin.X, sizeof(bits)); fold(bits);
		std::memcpy(&bits, &localOrigin.Y, sizeof(bits)); fold(bits);
		if (_minimapTrackTexture != nullptr && key == _minimapTrackTextureKey) {
			return;
		}
		_minimapTrackTextureKey = key;

		constexpr float TS = (float)Tiles::TileSet::DefaultTileSize;
		const std::int32_t pixelCount = boxWidth * boxHeight;
		// Two coverage masks side by side: the line's and the shadow's (see the feather texture of the mesh
		// path, whose edges fade over the outer third of the half-thickness - about a pixel here)
		constexpr float Feather = 1.0f;
		const float halfThicknesses[2] = { lineHalfThickness, shadowHalfThickness };
		SmallVector<std::uint8_t, 0> coverage((std::size_t)pixelCount * 2);
		std::memset(coverage.data(), 0, (std::size_t)pixelCount * 2);

		// An antialiased thick polyline: every pixel within the half-thickness of a segment is covered, with
		// the feather's worth of distance fading out. Segments are short (the centerline is subdivided), so
		// each one touches a few dozen pixels and the whole track takes well under a frame, once.
		const float reach = shadowHalfThickness + Feather;
		for (std::int32_t r = 0; r + 1 < (std::int32_t)_minimapRunOffsets.size(); r++) {
			std::int32_t a = _minimapRunOffsets[r], b = _minimapRunOffsets[r + 1];
			for (std::int32_t k = a; k + 1 < b; k++) {
				Vector2f p0 = localOrigin + (_minimapPoints[k] * TS - worldMin) * scale;
				Vector2f p1 = localOrigin + (_minimapPoints[k + 1] * TS - worldMin) * scale;
				Vector2f d = p1 - p0;
				const float lengthSq = d.X * d.X + d.Y * d.Y;

				const std::int32_t x0 = std::max<std::int32_t>(0, (std::int32_t)std::floor(std::min(p0.X, p1.X) - reach));
				const std::int32_t x1 = std::min<std::int32_t>(boxWidth - 1, (std::int32_t)std::ceil(std::max(p0.X, p1.X) + reach));
				const std::int32_t y0 = std::max<std::int32_t>(0, (std::int32_t)std::floor(std::min(p0.Y, p1.Y) - reach));
				const std::int32_t y1 = std::min<std::int32_t>(boxHeight - 1, (std::int32_t)std::ceil(std::max(p0.Y, p1.Y) + reach));
				for (std::int32_t y = y0; y <= y1; y++) {
					for (std::int32_t x = x0; x <= x1; x++) {
						Vector2f c((float)x + 0.5f, (float)y + 0.5f);
						// Distance from the pixel centre to the segment
						float t = (lengthSq > 0.0001f ? ((c.X - p0.X) * d.X + (c.Y - p0.Y) * d.Y) / lengthSq : 0.0f);
						t = std::clamp(t, 0.0f, 1.0f);
						Vector2f q = p0 + d * t;
						float dist = (c - q).Length();
						for (std::int32_t m = 0; m < 2; m++) {
							float alpha = std::clamp((halfThicknesses[m] - dist) / Feather + 1.0f, 0.0f, 1.0f);
							if (alpha > 0.0f) {
								std::uint8_t& pixel = coverage[m * pixelCount + y * boxWidth + x];
								pixel = std::max(pixel, (std::uint8_t)(alpha * 255.0f));
							}
						}
					}
				}
			}
		}

		// White with the coverage as alpha, so the sprite's colour is the line's (or the shadow's) colour
		SmallVector<std::uint8_t, 0> texels((std::size_t)pixelCount * 4);
		const bool resize = (_minimapTrackTextureSize.X != boxWidth || _minimapTrackTextureSize.Y != boxHeight);
		std::unique_ptr<Texture>* textures[2] = { &_minimapTrackTexture, &_minimapTrackShadowTexture };
		const char* names[2] = { "MinimapTrack", "MinimapTrackShadow" };
		for (std::int32_t m = 0; m < 2; m++) {
			for (std::int32_t i = 0; i < pixelCount; i++) {
				texels[i * 4 + 0] = 255;
				texels[i * 4 + 1] = 255;
				texels[i * 4 + 2] = 255;
				texels[i * 4 + 3] = coverage[m * pixelCount + i];
			}

			std::unique_ptr<Texture>& texture = *textures[m];
			if (texture == nullptr) {
				texture = std::make_unique<Texture>(names[m], Texture::Format::RGBA8, boxWidth, boxHeight);
			} else if (resize) {
				texture->Init(names[m], Texture::Format::RGBA8, 1, boxWidth, boxHeight);
			}
			texture->LoadFromTexels(texels.data(), 0, 0, boxWidth, boxHeight);
			texture->SetMinFiltering(SamplerFilter::Linear);
			texture->SetMagFiltering(SamplerFilter::Linear);
			texture->SetWrap(SamplerWrapping::ClampToEdge);
		}
		_minimapTrackTextureSize = Vector2i(boxWidth, boxHeight);
	}
}

#endif