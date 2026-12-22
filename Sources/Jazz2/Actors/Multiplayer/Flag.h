#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../ActorBase.h"

namespace Jazz2::Actors::Multiplayer
{
	/**
		@brief Capture The Flag flag/base marker

		Purely visual actor used in @ref Jazz2::Multiplayer::MpGameMode::CaptureTheFlag to represent a team's
		flag. The host and every client create and position their own from the synchronized state (sitting at the
		home base, or following its carrier); all capture logic lives in @ref Jazz2::Multiplayer::MpLevelHandler.
	*/
	class Flag : public ActorBase
	{
		DEATH_RUNTIME_OBJECT(ActorBase);

	public:
		Flag();

		/** @brief Returns the team this flag belongs to */
		std::uint8_t GetTeam() const {
			return _team;
		}

		/** @brief Preloads all assets required by this actor */
		static void Preload(const ActorActivationDetails& details);

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;

	private:
		std::uint8_t _team;
	};
}

#endif
