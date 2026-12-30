#include "CaptureTheFlagMode.h"

#if defined(WITH_MULTIPLAYER)

#include "../ServerInitialization.h"
#include "../Teams.h"

#include <Core/I18n.h>

using Death::_;

namespace Jazz2::Multiplayer::GameModes
{
	void CaptureTheFlagMode::OnDrawHUD(IGameModeContext& ctx, IGameModeHUD& hud, Actors::Player* player, const Rectf& view)
	{
		// The per-team capture counts are drawn by the generic team-score header; here we show each team's flag
		// status (home / taken) centered just below it, aligned under each team's count.
		// TRANSLATORS: Flag states shown in the HUD in Capture the Flag below each team's score (the flag is at its base, or carried by an enemy), keep it short
		const StringView flagStateText[] = { _("home"), _("taken") };
		std::uint8_t teamCount = ctx.GetCtfFlagStateCount();
		Rectf scoreArea = hud.GetTeamScoreArea(view);
		if (teamCount >= 2 && scoreArea.W > 0.0f) {
			float spacing = hud.GetTeamScoreSpacing();
			float startX = scoreArea.X + scoreArea.W * 0.5f - spacing * (teamCount - 1) * 0.5f;
			for (std::uint8_t team = 0; team < teamCount; team++) {
				float x = startX + team * spacing;
				std::uint8_t state = ctx.GetCtfFlagState(team);
				StringView label = flagStateText[state < 2 ? state : 0];
				hud.DrawHudText(GameModeFontType::Small, label, x, scoreArea.Y + 26.0f, 1.0f, UI::Alignment::Top,
					GetTeamColor(team), 0.7f, 0.88f);
			}
		}
	}

	RespawnDecision CaptureTheFlagMode::DecideRespawn(IGameModeContext& ctx, Actors::Player* player)
	{
		// Competitive modes respawn at a fresh spawn point with brief invulnerability (no checkpoints)
		RespawnDecision decision;
		decision.CanRespawn = true;
		decision.UseCheckpoint = false;
		decision.SpawnPos = ctx.GetSpawnPoint(player);
		decision.InvulnerableSecs = (float)ctx.GetServerConfiguration().SpawnInvulnerableSecs;
		return decision;
	}
}

#endif
