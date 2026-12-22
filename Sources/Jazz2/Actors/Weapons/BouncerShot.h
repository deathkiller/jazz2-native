#pragma once

#include "ShotBase.h"

namespace Jazz2::Actors::Weapons
{
	/**
		@brief Bouncer (shot)
		
		Elastic projectile that ricochets off walls, floors and ceilings while affected by gravity, bouncing
		around until its lifetime expires or it has bounced too many times. The powered-up variant may bounce more
		times and every bounce speeds it up instead of slowing it down.
	*/
	class BouncerShot : public ShotBase
	{
		DEATH_RUNTIME_OBJECT(ShotBase);

	public:
		/** @brief Creates a new instance */
		BouncerShot();

		/** @brief Called when the shot is fired */
		void OnFire(const std::shared_ptr<ActorBase>& owner, Vector2f gunspotPos, Vector2f speed, float angle, bool isFacingLeft);

		WeaponType GetWeaponType() override {
			return WeaponType::Bouncer;
		}

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		EventType GetPersistentType() const override;
		void OnPersistState(ActorStateArchive& ar) override;
		void OnUpdate(float timeMult) override;
		void OnEmitLights(SmallVectorImpl<LightEmitter>& lights) override;
		bool OnPerish(ActorBase* collider) override;
		void OnRicochet() override;

	private:
		/** @brief Speeds a bounce up along the horizontal direction in px per tick squared */
		static constexpr float Acceleration = 0.25f;
		/** @brief Constant downward acceleration on top of gravity in px per tick squared */
		static constexpr float ConstantFall = 6000.0f / 65536.0f;
		/** @brief Gravity of the shot in px per tick squared */
		static constexpr float Gravity = 0.125f;
		/** @brief Bounces after which the shot is spent, normal and powered-up */
		static constexpr std::int32_t MaxBounces = 16;
		static constexpr std::int32_t MaxBouncesPoweredUp = 32;
		/** @brief Distance in px from the center a wall is found at on each side */
		static constexpr float ProbeDistanceX = 2.0f;
		/** @brief The same for a floor and a ceiling */
		static constexpr float ProbeDistanceY = 4.0f;
		/** @brief Ticks before another bounce counts */
		static constexpr float BounceWaitTicks = 1.5f;

		void MoveAndBounce(float timeMult, Tiles::TileCollisionParams& params);
		bool IsWallAt(Vector2f offset, Tiles::TileCollisionParams& params);

		float _bounceWait;
		std::uint8_t _bounces;
	};
}