#pragma once

#include "ShotBase.h"

namespace Jazz2::Actors::Weapons
{
	/**
		@brief Pepper (shot)
		
		Projectile of the pepper spray (Spaz's special weapon), fired as a short-range spread of fast, briefly-lived
		particles with randomized speed and lifetime that fan out and quickly fade. The powered-up variant flies
		faster, lives longer and emits light. With the second parameter set it's a fireball instead, as the weapon
		fires when a level gives it a normal spread: a single fast bullet straight ahead.
	*/
	class PepperShot : public ShotBase
	{
		DEATH_RUNTIME_OBJECT(ShotBase);

	public:
		/** @brief Creates a new instance */
		PepperShot();

		/** @brief Called when the shot is fired */
		void OnFire(const std::shared_ptr<ActorBase>& owner, Vector2f gunspotPos, Vector2f speed, float angle, bool isFacingLeft);

		WeaponType GetWeaponType() override {
			return WeaponType::Pepper;
		}

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		EventType GetPersistentType() const override;
		/** @brief Activates a restored shot with its upgrades (`Params[0]`) and whether it's a fireball (`Params[1]`) */
		void GetPersistentParams(std::uint8_t (&params)[SpawnParamsSize]) const override;
		void OnUpdate(float timeMult) override;
		void OnEmitLights(SmallVectorImpl<LightEmitter>& lights) override;
		bool OnPerish(ActorBase* collider) override;
		void OnHitWall(float timeMult) override;
		void OnRicochet() override;

	private:
		bool _fireball;
	};
}