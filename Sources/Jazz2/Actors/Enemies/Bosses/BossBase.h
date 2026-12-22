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
		 * The level handler counts down to the end of the level for any other boss, see @ref UpdateDefeat().
		 */
		virtual bool CountsDownDeath() const {
			return false;
		}
		/** @brief Returns `true` once the boss is defeated, the level ends a while after that */
		virtual bool IsDefeated() const {
			return (_health <= 0);
		}
		/** @brief Counts down to the end of the level after the defeat, returns `true` when the level should end */
		bool UpdateDefeat(float timeMult) {
			return AdvanceDefeat(_defeatTicks, timeMult);
		}
		float GetAttackProtectionTime(bool isSpecialMove) const override {
			return 35.0f / TicksPerFrame;
		}
		bool HurtsAttackingPlayer() const override {
			return false;
		}
		/** @brief Sets the health the boss starts its fight with in place of its own, a level script gave it (0 for its own) */
		void SetBaseHealth(std::int32_t health) {
			_baseHealth = health;
		}

	protected:
		/** @brief Ticks from the defeat to the end of the level */
		static constexpr float DefeatEndTicks = 490.0f;

#ifndef DOXYGEN_GENERATING_OUTPUT
		std::int32_t _baseHealth;
#endif

		/** @brief Advances the ticks since the defeat, returns `true` when they reach the end of the level */
		bool AdvanceDefeat(float& ticks, float timeMult);
		/** @brief Returns the ticks after the defeat from which firing shortens the wait, negative if it never does */
		virtual float GetDefeatSkipTicks() const {
			return 281.0f;
		}
		/** @brief Returns how many ticks of the wait pass in one tick of the original */
		virtual float GetDefeatSpeed() const {
			return 1.0f;
		}

		bool OnTileDeactivated() override;
		bool RestartsAfterDeath() const override;
		std::int32_t GetFrozenHitDamage(std::int32_t damage) const override {
			return damage + 1;
		}
		void SetHealthByDifficulty(std::int32_t health) override;

	private:
		float _defeatTicks;
		float _ticksSinceFire;
	};
}