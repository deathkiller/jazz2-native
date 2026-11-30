#pragma once

#include "../ActorBase.h"

namespace Jazz2::Actors::Environment
{
	/**
		@brief Ambient sound
		
		Invisible level object that plays a looping background sound effect (such as wind,
		fire, or machinery noise) to add atmosphere to a region. It has no collision and
		does not interact with the player.
	*/
	class AmbientSound : public ActorBase
	{
		DEATH_RUNTIME_OBJECT(ActorBase);

	public:
		/** @brief Creates a new instance */
		AmbientSound();
		~AmbientSound();

		/** @brief Preloads all assets required by this actor */
		static void Preload(const ActorActivationDetails& details);

		/** @brief Returns the volume, 0 to 255 */
		std::uint8_t GetVolume() const;
		/** @brief Sets the volume, 0 to 255 - a silent one starts playing once it has some */
		void SetVolume(std::uint8_t volume);

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;

	private:
		/** @brief Frames between two attempts to restart a loop that was stopped from outside the game */
		static constexpr float RestartDelay = 60.0f;

		std::shared_ptr<AudioBufferPlayer> _sound;
		std::uint8_t _sfx;
		float _gain;
		float _restartDelay;

		void StartSound();
	};
}