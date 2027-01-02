#pragma once

#include "../ActorBase.h"

namespace Jazz2::Actors
{
	class Player;
}

namespace Jazz2::Actors::Collectibles
{
	/**
		@brief Base class of a collectible object
		
		Base for pickups that grant the player a bonus when collected on contact. It provides the behavior shared by
		all collectibles: the floating/bobbing animation, optional light emission when illuminated, and dispatching
		the collection logic to the deriving type.
	*/
	class CollectibleBase : public ActorBase
	{
		DEATH_RUNTIME_OBJECT(ActorBase);

#if defined(WITH_ANGELSCRIPT)
		// Shows a level script the position a floating collectible rests at, as the original has it
		friend class Jazz2::Scripting::Legacy::ScriptObjectHost;
#endif

	public:
		/**
			@brief Swarm of lights orbiting an illuminated collectible

			The effect is decoration, seeded at random and animated on its own, which is why it's reusable: an
			illuminated collectible in an online session is drawn by a stand-in that runs none of the object's
			logic, and reproducing the swarm there costs nothing --- whereas describing two dozen constantly
			moving lights to every client on every update would be by far the most expensive object in the level.
		*/
		class IlluminateLights
		{
		public:
			/** @brief Creates a new instance */
			IlluminateLights();

			/** @brief Seeds the swarm at @p elapsedFrames of the level, every swarm is in the same phase at the same time */
			void Create(float elapsedFrames);
			/** @brief Takes the swarm away */
			void Clear() {
				_lights.clear();
			}
			/** @brief Returns `true` if the swarm hasn't been seeded yet */
			bool IsEmpty() const {
				return _lights.empty();
			}
			/** @brief Advances the swarm */
			void OnUpdate(float timeMult);
			/** @brief Emits the swarm around the specified position */
			void OnEmitLights(SmallVectorImpl<LightEmitter>& lights, Vector2f pos) const;

		private:
			// Number of lights the swarm consists of
			static constexpr std::int32_t LightCount = 20;

			struct Light {
				float Intensity;
				float Distance;
				float Phase;
				float Speed;
			};

			SmallVector<Light, 0> _lights;
			float _time;
		};

		/** @brief Creates a new instance */
		CollectibleBase();

		bool OnHandleCollision(ActorBase* other) override;

		bool IsPassive() const override {
			return true;
		}

		/** @brief Makes the collectible untouchable for the specified number of frames, as one thrown out of a container is */
		void SetPickupDelay(float frames) {
			_pickupDelay = frames;
		}

		/** @brief Throws the collectible out of a container at the specified speed, it faces the way it flies and can't be picked up for @ref ThrownPickupDelay */
		void Throw(Vector2f speed);
		/** @brief Throws the collectible away at the specified speed by a blast, one that floats falls down then, it can still be picked up */
		void ThrowByBlast(Vector2f speed);

		/** @brief Gives the player a collectible that isn't in the level, as the pieces of a ring aren't, returns `false` if they don't take it */
		bool CollectDetached(Player* player);

		/** @brief Returns the graphics, `nullptr` if they aren't loaded */
		const GraphicResource* GetGraphics() const {
			return _currentAnimation;
		}

		/** @brief How long a collectible thrown out of a container can't be picked up, 17 ticks of the original */
		static constexpr float ThrownPickupDelay = 17.0f * 6.0f / 7.0f;

	protected:
#ifndef DOXYGEN_GENERATING_OUTPUT
		// Hide these members from documentation before refactoring
		std::int32_t _scoreValue;
		float _timeLeft;
#endif

		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;
		bool OnUpdateOutOfView(float timeMult) override;
		void OnHitWall(float timeMult) override;
		void OnPersistState(ActorStateArchive& ar) override;
		void OnEmitLights(SmallVectorImpl<LightEmitter>& lights) override;
		// Every observer reproduces the swarm from the remoted ActorState::Illuminated instead
		void OnEmitRemotedLights(SmallVectorImpl<LightEmitter>& lights) override { }
		bool IsIlluminatedStateRemoted() const override {
			return true;
		}

		/** @brief Called when the collectible is collected */
		virtual void OnCollect(Player* player);

		/** @brief Sets facing direction */
		void SetFacingDirection(bool inverse = false);

	private:
		// Returns how fast a belt below carries the floating collectible sideways, 0 if there is none
		float GetBeltSpeed() const;

		float _phase;
		float _startingY;
		float _pickupDelay;
		// Not in the level, see CollectDetached()
		bool _isDetached;
		std::unique_ptr<IlluminateLights> _illuminateLights;

	protected:
#ifndef DOXYGEN_GENERATING_OUTPUT
		bool _untouched;
#endif
	};
}