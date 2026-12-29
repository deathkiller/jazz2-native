#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "MpPlayer.h"

namespace Jazz2::Actors::Multiplayer
{
	/**
		@brief Remotable player in online session
		
		A client-side player whose control can be driven remotely by the server. The server can move it, warp it in
		and queue respawns, while local input and weapon changes are reconciled with the authoritative server state.
	*/
	class RemotablePlayer : public MpPlayer
	{
		DEATH_RUNTIME_OBJECT(MpPlayer);

	public:
		/** @brief Whether current weapon is being changed by the server */
		bool ChangingWeaponFromServer;

		/** @brief Whether the server says that the player is hurt, nothing else can hurt it */
		bool TakingDamageFromServer;

		/** @brief Whether the player should be respawned */
		bool RespawnPending;

		/** @brief Whether the level went back to a checkpoint with that respawn */
		bool RespawnReloadsLevel;

		/** @brief The position at which the player should respawn */
		Vector2f RespawnPos;

		/**
		 * @brief Creates a new instance
		 *
		 * @param peerDesc  Descriptor of the peer this player belongs to
		 */
		RemotablePlayer(std::shared_ptr<PeerDescriptor> peerDesc);

		/** @brief Warps the player in */
		void WarpIn(ExitType exitType);
		/** @brief Moves the player remotely */
		void MoveRemotely(Vector2f pos, Vector2f speed, Vector2f externalForce = Vector2f::Zero);

		bool Respawn(Vector2f pos) override;
		bool TakeDamage(std::int32_t amount, float pushForce = 0.0f, bool ignoreInvulnerable = false) override;

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		bool OnPerish(ActorBase* collider) override;
		void OnUpdate(float timeMult) override;

		void OnWaterSplash(Vector2f pos, bool inwards) override;

		bool FireCurrentWeapon(WeaponType weaponType) override;
		void SetCurrentWeapon(WeaponType weaponType, SetCurrentWeaponReason reason) override;

	private:
		bool _warpPending;
	};
}

#endif