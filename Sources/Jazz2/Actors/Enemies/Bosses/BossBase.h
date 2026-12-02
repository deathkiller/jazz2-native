#pragma once

#include "../EnemyBase.h"

namespace Jazz2::Actors
{
	class Player;
}

namespace Jazz2::Actors::Bosses
{
	/**
		@brief Base class of an enemy boss
		
		A boss is a powerful, level-ending enemy with a large health pool shown on a dedicated health bar.
		Defeating it typically completes the level and shows the level's end text.
	*/
	class BossBase : public Enemies::EnemyBase
	{
		DEATH_RUNTIME_OBJECT(Enemies::EnemyBase);

	public:
		/**
		 * @brief Called when the boss is activated
		 *
		 * Not called for a boss restored in the middle of its fight, its stored state has everything this sets up.
		 */
		virtual bool OnActivatedBoss() = 0;
		/** @brief Called when the boss is deactivated */
		virtual void OnDeactivatedBoss() {};

		/** @brief Called when a player died, returns `true` if the boss was deactivated */
		virtual bool OnPlayerDied();

	protected:
		bool OnTileDeactivated() override;
		bool RestartsAfterDeath() const override;
		float GetTurnLookAhead() const override {
			return 0.0f;
		}
		void SetHealthByDifficulty(std::int32_t health) override;
	};
}