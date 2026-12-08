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
		/** @brief Creates a new instance */
		BossBase();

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
		/**
		 * @brief Returns `true` if the boss dies over a while and ends the level itself then
		 *
		 * The level of any other boss ends as soon as it has no health left.
		 */
		virtual bool CountsDownDeath() const {
			return false;
		}
		/** @brief Sets the health the boss starts its fight with in place of its own, a level script gave it (0 for its own) */
		void SetBaseHealth(std::int32_t health) {
			_baseHealth = health;
		}

	protected:
#ifndef DOXYGEN_GENERATING_OUTPUT
		std::int32_t _baseHealth;
#endif

		bool OnTileDeactivated() override;
		bool RestartsAfterDeath() const override;
		float GetTurnLookAhead() const override {
			return 0.0f;
		}
		void SetHealthByDifficulty(std::int32_t health) override;
	};
}