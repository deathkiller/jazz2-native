#pragma once

#include "ShotBase.h"

namespace Jazz2::Actors::Weapons
{
	/**
		@brief Laser shield (shot)
		
		Beam emitted by the laser shield power-up. It never moves and lasts only a few ticks, on each of them it hits
		everything in the line it was fired along, through walls and out to the edge of the level, and breaks any
		destructible scenery in its way. Nothing stops or reflects it. It has no sprite, as in the original, it's only
		a row of light, see @ref EmitBeamLights().
	*/
	class ShieldLaserShot : public ShotBase
	{
		DEATH_RUNTIME_OBJECT(ShotBase);

	public:
		/** @brief How long the beam lasts, in ticks */
		static constexpr float LifeTicks = 4.0f;
		/** @brief How many times the beam hits, once on each tick after the one it was fired on */
		static constexpr std::int32_t HitCount = 3;
		/** @brief Damage of one hit of the beam */
		static constexpr std::int32_t HitStrength = 8;
		/** @brief How far an object may be off the line of the beam, or behind its start, and still be hit, in px */
		static constexpr float HitTolerance = 16.0f;
		/** @brief Speed the beam passes for to what it hits, in px per tick, a resting pickup is knocked away by it */
		static constexpr float HitSpeed = 6.0f;
		/** @brief How far the light of the beam reaches at most, past the edge of the view, in px */
		static constexpr float MaxLightReach = 1024.0f;

		/** @brief Creates a new instance */
		ShieldLaserShot();

		/** @brief Called when the shot is fired */
		void OnFire(const std::shared_ptr<ActorBase>& owner, Vector2f gunspotPos, Vector2f speed, float angle, bool isFacingLeft);

		bool OnHandleCollision(ActorBase* other) override;
		WeaponType GetWeaponType() override;
		bool ThawsFrozen() const override;
		ParticleDebrisEffect GetKillEffect() override;

		/** @brief Returns how far the light of a beam fired from @p pos along @p dir reaches */
		static float GetLightReach(ILevelHandler* levelHandler, Vector2f pos, Vector2f dir);
		/** @brief Emits the row of light of a beam, shared with the remote representation */
		static void EmitBeamLights(SmallVectorImpl<LightEmitter>& lights, Vector2f pos, Vector2f dir, float reach);

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		EventType GetPersistentType() const override;
		void OnPersistState(ActorStateArchive& ar) override;
		void OnUpdate(float timeMult) override;
		void OnUpdateHitbox() override;
		void OnEmitLights(SmallVectorImpl<LightEmitter>& lights) override;
		// `Multiplayer::RemoteLaserBeam` replays the row of light client-side, there is nothing to send
		void OnEmitRemotedLights(SmallVectorImpl<LightEmitter>& lights) override;
		bool OnPerish(ActorBase* collider) override;
		void OnHitWall(float timeMult) override;
		void OnRicochet() override;

	private:
		// Ticks since the beam was fired
		float _age;
		bool _expired;

		Vector2f GetDirection() const;
		void HitTargets(Vector2f dir);
		void DestroyTiles(Vector2f dir);
	};
}
