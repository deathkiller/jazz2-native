#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "PlayerOnServer.h"
#include "StateInterpolationBuffer.h"

namespace Jazz2::Actors::Multiplayer
{
	/**
		@brief Remote player in online session
		
		A connected client's player as simulated and shadowed on the server. Its input (pressed keys) and state are
		received from the owning client and applied here, with the reported position buffered and interpolated to
		smooth out network delay.
	*/
	class RemotePlayerOnServer : public PlayerOnServer
	{
		DEATH_RUNTIME_OBJECT(PlayerOnServer);

	public:
		/** @brief State flags of the remote player */
		enum class PlayerFlags {
			None = 0,					/**< None */

			SpecialMoveMask = 0x07,		/**< Mask of the current special move */

			IsFacingLeft = 0x10,		/**< Player is facing left */
			IsVisible = 0x20,			/**< Player is visible */
			IsActivelyPushing = 0x40,	/**< Player is actively pushing against something */

			EnableContinuousJump = 0x200,	/**< Continuous jump is enabled */
			GravityFlipped = 0x400,		/**< Gravity pulls the player up */
			IsSpectating = 0x800,		/**< Player spectates, so its position is the one of the camera */

			InMenu = 0x1000,			/**< Player has a menu open */
			InConsole = 0x2000			/**< Player has the console open */
		};

		/** @brief State flags */
		PlayerFlags Flags;
		/** @brief Pressed keys */
		std::uint64_t PressedKeys;
		/** @brief Previously pressed keys */
		std::uint64_t PressedKeysLast;
		/** @brief Keys the client sent last, @ref PressedKeys has also those released again in the same frame */
		std::uint64_t ReceivedKeys;
		/** @brief Limit of the view the client was told last, see @ref ILevelHandler::LimitCameraView() */
		std::int32_t LimitedViewLeft, LimitedViewWidth;

		DEATH_PRIVATE_ENUM_FLAGS(PlayerFlags);

		/**
		 * @brief Creates a new instance
		 *
		 * @param peerDesc  Descriptor of the peer this player belongs to
		 */
		RemotePlayerOnServer(std::shared_ptr<PeerDescriptor> peerDesc);

		bool IsContinuousJumpAllowed() const override;

		bool OnHandleCollision(ActorBase* other) override;
		bool OnLevelChanging(Actors::ActorBase* initiator, ExitType exitType) override;
		PlayerCarryOver PrepareLevelCarryOver() override;

		void WarpToPosition(Vector2f pos, WarpFlags flags) override;
		void EnableFlyCheat(bool active) override;
		bool Freeze(float timeLeft) override;
		bool HoldAt(Vector2f pos, float time) override;
		void SetInvulnerability(float timeLeft, InvulnerableType type) override;

		void AddScore(std::int32_t amount) override;
		bool AddHealth(std::int32_t amount) override;
		bool AddLives(std::int32_t count) override;
		bool AddAmmo(WeaponType weaponType, std::int16_t count) override;
		void AddWeaponUpgrade(WeaponType weaponType, std::uint8_t upgrade) override;
		bool SetDizzy(float timeLeft) override;

		bool FireCurrentWeapon(WeaponType weaponType) override;
		void EmitWeaponFlare() override;
		void SetCurrentWeapon(WeaponType weaponType, SetCurrentWeaponReason reason) override;

		/** @brief Synchronizes the player with server, @p clientTime is when the client sent it by its own clock, in microseconds */
		void SyncWithServer(Vector2f pos, Vector2f speed, PlayerFlags flags, std::int64_t clientTime);

		/** @brief Forcefully resynchronizes the player with server (e.g., after respawning or warping) */
		void ForceResyncWithServer(Vector2f pos, Vector2f speed);

		void UpdateRendererPosition() override;

		/** @brief Returns the interpolated position the player is drawn at, it trails @ref GetPos() by the network delay */
		Vector2f GetDisplayPos() const {
			return _displayPos;
		}
		/** @brief Returns the interpolated position the player is drawn at in the given time, see @ref StateInterpolationBuffer::Now() */
		Vector2f GetDisplayPosAt(std::int64_t now) const;
		/** @brief Draws the player where it is right now, after it was moved elsewhere */
		void ResetDisplayPos();

		Vector2f GetDrawnPosOffset() const override {
			return _displayPos - _pos;
		}

	protected:
#ifndef DOXYGEN_GENERATING_OUTPUT
		StateInterpolationBuffer _stateBuffer;
		RemoteClock _clientClock;
		Vector2f _displayPos;
		/** @brief Last "being stood on" state sent to the owning client, to only resync on change */
		bool _beingStoodOnLastSent = false;
		// The server flipped the gravity, the flag of the client is ignored until it has flipped too
		bool _gravityFlipRequested;
#endif

		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;
		void OnEmitLights(SmallVectorImpl<LightEmitter>& lights) override;
		void SetGravityFlipped(bool value) override;

		// Moves the player back onto the ground it lost only because of how precisely its position was sent
		void RestoreRoundedFooting();

		void OnPushSolidObject(float timeMult, float pushSpeedX) override;
		void OnHitSpring(Vector2f pos, Vector2f force, bool keepSpeedX, bool keepSpeedY, bool& removeSpecialMove) override;
	};
}

#endif