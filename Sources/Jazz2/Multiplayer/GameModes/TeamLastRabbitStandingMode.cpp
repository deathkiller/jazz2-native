#include "TeamLastRabbitStandingMode.h"

#if defined(WITH_MULTIPLAYER)

#include "../ServerInitialization.h"
#include "../../Actors/Player.h"
#include "../../../nCine/Base/Algorithms.h"
#include "../../../nCine/Base/Random.h"

#include <Core/I18n.h>

#include <float.h>
#include <algorithm>

namespace Jazz2::Multiplayer::GameModes
{
	TeamLastRabbitStandingMode::TeamLastRabbitStandingMode()
		: _reserve{}, _teamPlaying{}, _outCounter(0)
	{
	}

	void TeamLastRabbitStandingMode::OnRoundStarted(IGameModeContext& ctx)
	{
		const auto& config = ctx.GetServerConfiguration();
		std::uint8_t teamCount = ctx.GetTeamCount();
		_outCounter = 0;

		for (std::uint8_t team = 0; team < MaxTeamCount; team++) {
			_reserve[team] = 0;
			_teamPlaying[team] = false;
			if (team >= teamCount) {
				continue;
			}

			SmallVector<Actors::Player*, 0> members;
			for (auto* player : ctx.GetPlayers()) {
				if (!ctx.IsSpectating(player) && ctx.GetPlayerState(player).Team == team) {
					members.push_back(player);
				}
			}
			if (members.empty()) {
				continue;
			}
			_teamPlaying[team] = true;

			// Who gets the lives when a team has more players than it may is random
			Random().Shuffle(arrayView(members));
			std::int32_t holderCount = std::min((std::int32_t)members.size(), (std::int32_t)config.MaxTeamPlayersWithLives);
			nCine::sort(members.begin(), members.begin() + holderCount, [](Actors::Player* a, Actors::Player* b) {
				return (a->GetPlayerIndex() < b->GetPlayerIndex());
			});

			std::int32_t teamLives = (std::int32_t)config.TeamLives;
			std::int32_t given = 0;
			for (std::int32_t i = 0; i < (std::int32_t)members.size(); i++) {
				auto& state = ctx.GetPlayerState(members[i]);
				state.ModeParticipant = true;
				if (i < holderCount) {
					state.ModeLives = std::min(GetShare(teamLives, i, holderCount), (std::int32_t)config.PlayerLives);
					given += state.ModeLives;
					ctx.SyncPlayerModeState(members[i]);
				} else {
					TakeOut(ctx, members[i]);
					ctx.SetPlayerOut(members[i], true);
				}
			}
			_reserve[team] = std::max<std::int32_t>(teamLives - given, 0);
		}

		ctx.SyncTeamScores();
	}

	void TeamLastRabbitStandingMode::OnUpdate(IGameModeContext& ctx, float timeMult)
	{
		// A player who joins after the round started is out, or waits for the reserve if late joiners are allowed
		for (auto* player : ctx.GetPlayers()) {
			if (ctx.IsSpectating(player)) {
				continue;
			}
			auto& state = ctx.GetPlayerState(player);
			if (state.ModeParticipant) {
				continue;
			}

			state.ModeParticipant = true;
			if (state.Team < MaxTeamCount && !_teamPlaying[state.Team] && CountPlayingTeams(ctx) < 2) {
				// Nobody could win a round of a single team, so the first one to play for another gets its lives
				std::int32_t teamLives = (std::int32_t)ctx.GetServerConfiguration().TeamLives;
				_teamPlaying[state.Team] = true;
				state.ModeLives = std::min(teamLives, (std::int32_t)ctx.GetServerConfiguration().PlayerLives);
				_reserve[state.Team] = teamLives - state.ModeLives;
				ctx.SyncPlayerModeState(player);
				ctx.SyncTeamScores();
				continue;
			}

			state.ModeLives = 0;
			TakeOut(ctx, player);
			if (ctx.GetServerConfiguration().LateJoinersCanPlay && state.Team < MaxTeamCount && _teamPlaying[state.Team]) {
				DistributeReserve(ctx, state.Team);
			}
			if (IsEliminated(ctx, player)) {
				ctx.SetPlayerOut(player, true);
			}
		}
	}

	void TeamLastRabbitStandingMode::OnPlayerTeamChanged(IGameModeContext& ctx, Actors::Player* player)
	{
		// A team without anybody at the start of the round can win with the player who came from another one
		const auto& state = ctx.GetPlayerState(player);
		if (state.Team < MaxTeamCount && state.ModeLives > 0) {
			_teamPlaying[state.Team] = true;
		}
	}

	void TeamLastRabbitStandingMode::OnPlayerKilled(IGameModeContext& ctx, Actors::Player* victim, Actors::Player* killer)
	{
		// Hurting a player who is out changes nothing
		if (IsEliminated(ctx, victim)) {
			return;
		}

		auto& state = ctx.GetPlayerState(victim);
		if (state.ModeLives > 0) {
			state.ModeLives--;
		}

		if (state.ModeLives <= 0) {
			TakeOut(ctx, victim);
			if (state.Team < MaxTeamCount) {
				DistributeReserve(ctx, state.Team);
			}
			if (IsEliminated(ctx, victim)) {
				ctx.ShowAlertToAllPlayers(ServerMessage(ServerMessageType::PlayerIsOut, ctx.GetPlayerName(victim)));
			}
		}

		ctx.SyncPlayerModeState(victim);
		ctx.SyncTeamScores();
	}

	void TeamLastRabbitStandingMode::OnPlayerLeft(IGameModeContext& ctx)
	{
		// The reserve goes to the teammates who are out, if the only one with lives is gone
		std::uint8_t teamCount = ctx.GetTeamCount();
		for (std::uint8_t team = 0; team < teamCount; team++) {
			if (_teamPlaying[team]) {
				DistributeReserve(ctx, team);
			}
		}
		ctx.SyncTeamScores();
	}

	RespawnDecision TeamLastRabbitStandingMode::DecideRespawn(IGameModeContext& ctx, Actors::Player* player)
	{
		RespawnDecision decision = CustomGameModeBase::DecideRespawn(ctx, player);
		decision.CanRespawn = (ctx.GetPlayerState(player).ModeLives > 0);
		return decision;
	}

	GameEndResult TeamLastRabbitStandingMode::CheckGameEnds(IGameModeContext& ctx)
	{
		// The lives of a team count only with somebody to play them
		bool isAlive[MaxTeamCount] = {};
		for (auto* player : ctx.GetPlayers()) {
			auto& state = ctx.GetPlayerState(player);
			if (state.Team < MaxTeamCount && state.ModeLives > 0 && !IsEliminated(ctx, player) && !ctx.IsSpectatingByChoice(player)) {
				isAlive[state.Team] = true;
			}
		}

		std::uint8_t teamCount = ctx.GetTeamCount();
		std::int32_t aliveTeams = 0;
		std::uint8_t lastAliveTeam = 0;
		for (std::uint8_t team = 0; team < teamCount; team++) {
			if (_teamPlaying[team] && isAlive[team]) {
				aliveTeams++;
				lastAliveTeam = team;
			}
		}

		if (CountPlayingTeams(ctx) < 2 || aliveTeams > 1) {
			return GameEndResult::None();
		}
		return (aliveTeams == 1 ? GameEndResult::TeamWins(lastAliveTeam) : GameEndResult::Draw());
	}

	bool TeamLastRabbitStandingMode::TryGetTeamScore(IGameModeContext& ctx, std::uint8_t team, std::uint32_t& score)
	{
		// Lives of the players and the reserve of the team
		std::int32_t lives = (team < MaxTeamCount ? _reserve[team] : 0);
		for (auto* player : ctx.GetPlayers()) {
			auto& state = ctx.GetPlayerState(player);
			if (state.Team == team && !IsEliminated(ctx, player)) {
				lives += std::max<std::int32_t>(state.ModeLives, 0);
			}
		}
		score = (std::uint32_t)lives;
		return true;
	}

	bool TeamLastRabbitStandingMode::TryGetTeamExtra(IGameModeContext& ctx, std::uint8_t team, std::uint32_t& value)
	{
		// The lives in the reserve of the team
		value = (team < MaxTeamCount ? (std::uint32_t)std::max<std::int32_t>(_reserve[team], 0) : 0);
		return true;
	}

	std::uint32_t TeamLastRabbitStandingMode::GetStateScore(const MpPlayerState& state) const
	{
		return (std::uint32_t)std::max<std::int32_t>(state.ModeLives, 0);
	}

	StringView TeamLastRabbitStandingMode::GetScoreboardLabel() const
	{
		return _("Lives");
	}

	void TeamLastRabbitStandingMode::OnDrawHUD(IGameModeContext& ctx, IGameModeHUD& hud, Actors::Player* player, const Rectf& view)
	{
		DrawScoreLine(ctx, hud, view, _("Lives"), (std::uint32_t)std::max<std::int32_t>(ctx.GetPlayerState(player).ModeLives, 0), false);

		// The lives left in the reserve of each team, under its score
		std::uint8_t teamCount = ctx.GetTeamCount();
		for (std::uint8_t team = 0; team < teamCount; team++) {
			std::uint32_t reserve;
			if (ctx.GetSyncedTeamExtra(team, reserve)) {
				// TRANSLATORS: Shown in the HUD in Team Last Rabbit Standing under the lives of a team, {} is the number of lives in its reserve
				DrawUnderTeamScore(ctx, hud, view, team, _f("reserve {}", reserve));
			}
		}
	}

	void TeamLastRabbitStandingMode::TakeOut(IGameModeContext& ctx, Actors::Player* player)
	{
		auto& state = ctx.GetPlayerState(player);
		state.ModeLives = 0;
		state.ModeCarried = ++_outCounter;
		if (state.DeathElapsedFrames == FLT_MAX) {
			state.DeathElapsedFrames = ctx.GetElapsedFrames();
		}
		SetFlag(ctx, player, PlayerModeFlags::Eliminated, true);
		ctx.SyncPlayerModeState(player);
	}

	void TeamLastRabbitStandingMode::DistributeReserve(IGameModeContext& ctx, std::uint8_t team)
	{
		if (_reserve[team] <= 0) {
			return;
		}

		const auto& config = ctx.GetServerConfiguration();
		SmallVector<Actors::Player*, 0> outPlayers;
		std::int32_t holders = 0;
		for (auto* player : ctx.GetPlayers()) {
			auto& state = ctx.GetPlayerState(player);
			if (state.Team != team || ctx.IsSpectatingByChoice(player)) {
				continue;
			}
			if (IsEliminated(ctx, player)) {
				outPlayers.push_back(player);
			} else if (state.ModeLives > 0) {
				holders++;
			}
		}

		// Those out the longest first
		nCine::sort(outPlayers.begin(), outPlayers.end(), [&ctx](Actors::Player* a, Actors::Player* b) {
			return (ctx.GetPlayerState(a).ModeCarried < ctx.GetPlayerState(b).ModeCarried);
		});

		std::int32_t slots = std::max<std::int32_t>((std::int32_t)config.MaxTeamPlayersWithLives - holders, 0);
		std::int32_t count = std::min((std::int32_t)outPlayers.size(), slots);
		std::int32_t reserve = _reserve[team];
		for (std::int32_t i = 0; i < count; i++) {
			std::int32_t lives = std::min(GetShare(reserve, i, count), (std::int32_t)config.PlayerLives);
			if (lives <= 0) {
				continue;
			}

			auto* player = outPlayers[i];
			auto& state = ctx.GetPlayerState(player);
			_reserve[team] -= lives;
			state.ModeLives = lives;
			state.ModeCarried = 0;
			state.DeathElapsedFrames = FLT_MAX;
			SetFlag(ctx, player, PlayerModeFlags::Eliminated, false);
			ctx.SyncPlayerModeState(player);
			// Back in the game, if it was already watching
			ctx.SetPlayerOut(player, false);
		}
	}

	std::int32_t TeamLastRabbitStandingMode::CountPlayingTeams(IGameModeContext& ctx) const
	{
		std::int32_t count = 0;
		std::uint8_t teamCount = ctx.GetTeamCount();
		for (std::uint8_t team = 0; team < teamCount; team++) {
			if (_teamPlaying[team]) {
				count++;
			}
		}
		return count;
	}

	std::int32_t TeamLastRabbitStandingMode::GetShare(std::int32_t lives, std::int32_t index, std::int32_t count)
	{
		return (lives * (index + 1)) / count - (lives * index) / count;
	}
}

#endif
