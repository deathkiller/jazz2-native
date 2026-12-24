#pragma once

#include "ActorBase.h"

namespace Jazz2::Actors
{
	/**
		@brief Explosion effects
		
		A transient visual effect actor spawned when something is destroyed, such as a projectile impact,
		an enemy death or a smoke/debris puff. It plays a single animation and then disappears. Covers
		several explosion and smoke variants (see @ref Type). Most of them are drawn as procedural effects instead of
		the animation if those are enabled, see @ref CreateEffect().
	*/
	class Explosion : public ActorBase
	{
		DEATH_RUNTIME_OBJECT(ActorBase);

	public:
		/** @brief Explosion effect type */
		enum class Type {
			Tiny,				/**< Tiny explosion */
			TinyBlue,			/**< Tiny blue explosion */
			TinyDark,			/**< Tiny dark explosion */
			Small,				/**< Small explosion */
			SmallDark,			/**< Small dark explosion */
			Large,				/**< Large explosion */

			SmokeBrown,			/**< Brown smoke */
			SmokeGray,			/**< Gray smoke */
			SmokeWhite,			/**< White smoke */
			SmokePoof,			/**< Smoke poof */

			WaterSplash,		/**< Water splash */

			Pepper,				/**< Pepper spray impact */
			RF,					/**< RF missile explosion */
			RFUpgraded,			/**< Upgraded RF missile explosion */

			Generator,			/**< Generator (de)activation effect */

			IceShrapnel,		/**< Ice shrapnel */
		};

		/** @brief Creates a new instance */
		Explosion();

		/**
			@brief Spawns an explosion effect of a given type at a given position
			
			Smoke variants are decorative only and are skipped entirely when @ref PreferencesCache::Particles
			is set to @ref ParticleQuality::Off. A moving effect (@ref Type::IceShrapnel) also gets @p speed, the speed
			of what it comes from.
		*/
		static void Create(ILevelHandler* levelHandler, const Vector3i& pos, Type type, float scale = 1.0f, Vector2f speed = Vector2f::Zero);
		/**
			@brief Spawns the procedural effect of an explosion of a given type, without the explosion itself
			
			Returns `false` if the type has none, the effects are not drawn (see @ref ILevelHandler::GetEffects()) or it's
			too far to be seen, the sprite has to be drawn then.
		*/
		static bool CreateEffect(ILevelHandler* levelHandler, const Vector3i& pos, Type type, float scale);

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;
		bool OnDraw(RenderQueue& renderQueue) override;
		void OnUpdateHitbox() override;
		void OnEmitLights(SmallVectorImpl<LightEmitter>& lights) override;
		void OnAnimationFinished() override;

	private:
		Type _type;
		float _lightBrightness;
		float _lightIntensity;
		float _lightRadiusNear;
		float _lightRadiusFar;
		float _scale;
		float _time;
		// Procedural effects were spawned instead of the sprite
		bool _isEffectDrawn;
	};
}