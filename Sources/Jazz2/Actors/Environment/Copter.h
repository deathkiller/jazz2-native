#pragma once

#include "../ActorBase.h"
#include "../../../nCine/Base/FrameTimer.h"

namespace Jazz2::Actors::Environment
{
	/**
		@brief Copter
		
		Flight item (the Lizard's spinning helicopter pack) that the player can grab to gain
		temporary hovering flight. Its time runs since it appeared, whether somebody rides it or not.
		Once the ride is over, it rises on its own and disappears.
	*/
	class Copter : public ActorBase
	{
		DEATH_RUNTIME_OBJECT(ActorBase);

	public:
		/** @brief How long a ride lasts if the level doesn't tell, in frames */
		static constexpr float DefaultRideTime = 4.0f * FrameTimer::FramesPerSecond;

		/** @brief Creates a new instance */
		Copter();
		~Copter();

		/** @brief Preloads all assets required by this actor */
		static void Preload(const ActorActivationDetails& details);

		bool OnHandleCollision(ActorBase* other) override;

		/** @brief Unmounts from the lizard that carries it, its time starts now */
		void Unmount(float rideTime);
		/** @brief Returns how long it can still carry a player, in frames */
		float GetRideTimeLeft() const;
		/** @brief Returns `true` if a player rides it */
		bool IsRidden() const;
		/** @brief Makes a copter restored without its rider (see @ref IsRidden()) mounted by nobody, so a player can take it again */
		void PrepareForRider();

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;
		void OnDetach(ActorBase* parent) override;
		EventType GetPersistentType() const override;
		void GetPersistentParams(std::uint8_t (&params)[SpawnParamsSize]) const override;
		void OnPersistState(ActorStateArchive& ar) override;

	private:
		// Measured in the original, in frames
		static constexpr float FreeTime = 4.0f * FrameTimer::FramesPerSecond;
		static constexpr float MaxRideTime = 9.0f * FrameTimer::FramesPerSecond;
		static constexpr float BlinkTime = 1.0f * FrameTimer::FramesPerSecond;
		static constexpr float RiseSpeed = 0.25f * 70.0f / FrameTimer::FramesPerSecond;

		enum class State {
			Free,
			Unmounted,
			Mounted
		};

		Vector2f _originPos;
		// Time since it appeared
		float _age;
		// Zero once a ride is over, nobody can take it anymore
		float _rideTime;
		State _state;
		bool _ridden;
#if defined(WITH_AUDIO)
		std::shared_ptr<AudioBufferPlayer> _noise;
#endif
		float _noiseDec;
	};
}