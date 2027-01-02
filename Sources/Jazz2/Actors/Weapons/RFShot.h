#pragma once

#include "ShotBase.h"
#include "../Player.h"

namespace Jazz2::Actors::Weapons
{
	/**
		@brief RF (shot)
		
		Rocket-fuel (RF) missile that flies straight while trailing smoke and explodes on impact with a wall or after
		its short lifetime, pushing nearby players away with its blast. RF missiles are fired in a spread, and the
		powered-up variant produces a larger explosion.
	*/
	class RFShot : public ShotBase
	{
		DEATH_RUNTIME_OBJECT(ShotBase);

	public:
		/** @brief Creates a new instance */
		RFShot();

		/** @brief Called when the shot is fired */
		void OnFire(const std::shared_ptr<ActorBase>& owner, Vector2f gunspotPos, Vector2f speed, float angle, bool isFacingLeft);
		/**
		 * @brief Sets which of the rockets fired together this is, set before @ref OnFire()
		 *
		 * @param spread            -1 flies up from the aim, +1 down, 0 straight on
		 * @param fromStandstill    Whether it starts without a speed of its own, as the first one of the second bird does
		 */
		void SetSpread(float spread, bool fromStandstill = false) {
			_spread = spread;
			_fromStandstill = fromStandstill;
		}

		WeaponType GetWeaponType() override {
			return WeaponType::RF;
		}

		/** @brief Throws players near a position away as the blast of a rocket does, @p shot is what blew up and @p owner who fired it */
		static void BlastPlayers(ILevelHandler* levelHandler, ActorBase& shot, Vector2f pos, Player* owner);

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		EventType GetPersistentType() const override;
		void OnPersistState(ActorStateArchive& ar) override;
		void OnUpdate(float timeMult) override;
		void OnEmitLights(SmallVectorImpl<LightEmitter>& lights) override;
		bool OnPerish(ActorBase* collider) override;
		void OnHitWall(float timeMult) override;
		void OnRicochet() override;

	private:
		/** @brief Ticks between a rocket reaching a wall and its blast, what it throws moves a tick after that */
		static constexpr float BlastDelayTicks = 1.0f;
		/** @brief Ticks a rocket is hidden for after it starts */
		static constexpr float HiddenTicks = 8.0f;
		/** @brief Ticks a rocket stands still for after it's fired */
		static constexpr float StartDelayTicks = 1.0f;
		/** @brief @ref _blastDelayLeft when the fuse has not been lit, so reaching a wall twice cannot restart it */
		static constexpr float BlastDelayUnarmed = -1.0f;
		/** @brief Distance the blast throws players within, measured in the original */
		static constexpr float BlastReach = 50.0f;
		/** @brief Angle in radians a rocket at the side is turned by if fired up */
		static constexpr float UpSpreadAngle = 0.201f;

		float _smokeTimer;
		/** @brief Counts @ref BlastDelayTicks down once a wall has been reached; @ref BlastDelayUnarmed until then */
		float _blastDelayLeft;
		float _startDelayLeft;
		float _hiddenLeft;
		float _spread;
		bool _fromStandstill;
	};
}