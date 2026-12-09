#pragma once

#include "ActorBase.h"

namespace Jazz2::Actors
{
	/**
		@brief Base class of a (pushable) solid object
		
		Base for solid objects that the player and other actors can stand on and that block movement. Depending on
		its flags, a solid object can act as a one-way platform and can be pushed horizontally by the player.
	*/
	class SolidObjectBase : public ActorBase
	{
		DEATH_RUNTIME_OBJECT(ActorBase);

	public:
		/** @brief Creates a new instance */
		SolidObjectBase();
		~SolidObjectBase();

		/** @brief Whether the object can be passed through from below (i.e. acts as a one-way platform) */
		bool IsOneWay;
		/** @brief Whether the object can be pushed by a player */
		bool Movable;

		/** @brief Pushes the object in a given direction and returns the resulting horizontal speed (0 if it cannot move) */
		float Push(bool left, float timeMult);
		/**
			@brief Stops an in-progress push at once, without the usual @ref PushDecayTime coast

			The coast is what keeps an ordinary push looking smooth across the frames where the contact probe
			misses. A sidekick has no use for it: the original stops the object on the same tick the kick's
			drive ends, so leaving it in added seven ticks of free travel to every one of Lori's kicks.
		*/
		void StopPushing();
		/** @brief Returns the horizontal speed it's pushed by now, 0 if it isn't */
		float GetPushSpeedX() const {
			return (_pushingTime > 0.0f ? _pushingSpeedX : 0.0f);
		}

	protected:
		/** @{ @name Constants */

		/** @brief Horizontal speed applied while the object is being pushed */
		static constexpr float PushSpeed = 0.5f;
		/** @brief Time (in frames) the push persists after the player stops pushing */
		static constexpr float PushDecayTime = 6.0f;

		/** @} */

		void OnUpdate(float timeMult) override;

	private:
		float _pushingSpeedX;
		float _pushingTime;
		// The frame Push() moved it in, a push moves it once in a frame (see OnUpdate())
		std::uint32_t _pushedFrame;

		bool TryPushInternal(float timeMult, float speedX);
	};
}