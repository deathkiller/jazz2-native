#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../Player.h"
#include "../../Multiplayer/PeerDescriptor.h"
#include "../../../nCine/Base/FrameTimer.h"

using namespace Jazz2::Multiplayer;

namespace Jazz2::Multiplayer
{
	class MpLevelHandler;
}

namespace Jazz2::Actors::Multiplayer
{
	/**
		@brief Player in online session
		
		Base for any player participating in a multiplayer session. It extends the single-player @ref Player with a
		peer descriptor identifying the connected peer the player belongs to, and with shared networked behavior such
		as resolving standing on top of another player.
	*/
	class MpPlayer : public Player
	{
		DEATH_RUNTIME_OBJECT(Player);

		friend class Jazz2::Multiplayer::MpLevelHandler;

	public:
		/** @brief How long @ref PlayerAction::Fire has to be held to join the game from spectate mode, in frames */
		static constexpr float SpectateJoinHoldTime = 2.0f * FrameTimer::FramesPerSecond;

		/** @brief Returns session peer descriptor */
		std::shared_ptr<PeerDescriptor> GetPeerDescriptor();
		/** @overload */
		std::shared_ptr<const PeerDescriptor> GetPeerDescriptor() const;

		/** @brief Returns how far the spectator is in holding @ref PlayerAction::Fire to join the game, from 0 to 1 */
		float GetSpectateJoinProgress() const;
		/** @brief Returns `true` for a while after the spectator asked to join the game */
		bool IsSpectateJoinPending() const;
		/** @brief Moves a spectator, who isn't seen by anybody, to another place */
		void MoveSpectator(Vector2f pos);

	protected:
		MpPlayer();

#ifndef DOXYGEN_GENERATING_OUTPUT
		std::shared_ptr<PeerDescriptor> _peerDesc;
		float _spectateJoinHold;
		float _spectateJoinCooldown;

		Task<bool> OnActivatedAsync(const Actors::ActorActivationDetails& details) override;

		/**
		 * @brief Drives the spectator camera, either free-flying or locked onto another player
		 *
		 * Extends the free camera of @ref Player::OnHandleSpectate() with a follow mode: @ref PlayerAction::Jump
		 * starts following, while locked on the movement keys (which aren't flying the camera then) and
		 * @ref PlayerAction::Jump step between players and @ref PlayerAction::Run releases the camera, unless an admin
		 * locked all spectators onto one player (see @ref Jazz2::Multiplayer::MpLevelHandler::IsSpectateFocusLocking()). Holding
		 * @ref PlayerAction::Fire for @ref SpectateJoinHoldTime joins the game. Only ever runs for the player of the
		 * local session; the server-side shadow of a remote spectator keeps getting its position from the owning client.
		 */
		void OnHandleSpectate(float timeMult) override;
#endif
	};
}

#endif