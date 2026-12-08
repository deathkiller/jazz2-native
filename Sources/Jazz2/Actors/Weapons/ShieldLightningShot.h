#pragma once

#include "ShotBase.h"

namespace Jazz2::Actors::Weapons
{
	/**
		@brief Lightning shield (shot)
		
		Projectile emitted by the lightning shield power-up. It flies straight while emitting a continuous crackling
		noise that tracks its position, ricochets off ricochet events and dissipates on hitting a wall. Where the procedural
		effects are drawn, it's a blob of plasma instead of its sprite, see @ref Effects::EffectSystem::CreatePlasma().
	*/
	class ShieldLightningShot : public ShotBase
	{
		DEATH_RUNTIME_OBJECT(ShotBase);

	public:
		/** @brief Creates a new instance */
		ShieldLightningShot();
		~ShieldLightningShot();

		/** @brief Called when the shot is fired */
		void OnFire(const std::shared_ptr<ActorBase>& owner, Vector2f gunspotPos, Vector2f speed, float angle, bool isFacingLeft);

		WeaponType GetWeaponType() override {
			return WeaponType::Blaster;
		}

		/** @brief Radius of the blob of plasma drawn in place of the sprite where the procedural effects are drawn */
		static constexpr float PlasmaRadius = 4.5f;

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		EventType GetPersistentType() const override;
		void OnPersistState(ActorStateArchive& ar) override;
		void OnUpdate(float timeMult) override;
		bool OnDraw(RenderQueue& renderQueue) override;
		void OnUpdateHitbox() override;
		void OnEmitLights(SmallVectorImpl<LightEmitter>& lights) override;
		bool OnPerish(ActorBase* collider) override;
		void OnHitWall(float timeMult) override;
		void OnRicochet() override;

	private:
#if defined(WITH_AUDIO)
		std::shared_ptr<AudioBufferPlayer> _noise;
#endif
	};
}