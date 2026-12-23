#pragma once

#include "../ActorBase.h"

namespace Jazz2::Actors
{
	class Player;
}

namespace Jazz2::Actors::Environment
{
	/**
		@brief Eva
		
		Eva Earlong, the rabbit who waits at the end of certain levels. When a player who has been
		turned into a frog gets to her left side, she gives a kiss that reverts the frog morph back to the
		normal rabbit form. The player is held in front of her until she's done.
	*/
	class Eva : public ActorBase
	{
		DEATH_RUNTIME_OBJECT(ActorBase);

	public:
		/** @brief Creates a new instance */
		Eva();

		/** @brief Preloads all assets required by this actor */
		static void Preload(const ActorActivationDetails& details);

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;

	private:
		// All of it is measured in the original, in its ticks and pixels: where the frog is held against her, how close
		// to the point at her height it's noticed, when the kiss is heard and when she lets the player go
		static constexpr float KissOffsetX = -32.0f;
		static constexpr float KissOffsetY = 10.0f;
		static constexpr float KissReach = 16.0f;
		static constexpr float KissSoundTicks = 99.0f;
		static constexpr float KissTicks = 216.0f;
		// How far above her event she starts to look for the ground
		static constexpr float GroundSearchOffset = 15.0f;

		float _animationTime;
		float _kissSoundLeft;

		// Puts her on the first ground below the middle of her sprite
		void PlaceOnGround();
		// Returns the closest frog she can kiss, or `nullptr`
		Player* FindFrog() const;
		void Kiss(Player* player);
	};
}