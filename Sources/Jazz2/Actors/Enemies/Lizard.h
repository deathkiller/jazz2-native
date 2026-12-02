#pragma once

#include "EnemyBase.h"

namespace Jazz2::Actors::Enemies
{
	/**
		@brief Lizard
		
		Grounded reptile that walks back and forth, hissing occasionally and turning around at walls and
		ledges. It can also drop in from above after losing its copter, harming the player only on
		contact. Defeated by a single hit, with a festive Xmas variant available.
	*/
	class Lizard : public EnemyBase
	{
		DEATH_RUNTIME_OBJECT(EnemyBase);

	public:
		/** @brief Creates a new instance */
		Lizard();

		/** @brief Preloads all assets required by this actor */
		static void Preload(const ActorActivationDetails& details);

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;
		// Measured in JJ2+: it walks through Stop Enemy and turns only at walls and ledges
		bool StopsAtStopEnemy() const override {
			return false;
		}
		float GetTurnLookAhead() const override {
			return 0.0f;
		}
		void OnUpdateHitbox() override;
		void OnHitFloor(float timeMult) override;
		void OnHitWall(float timeMult) override;
		bool OnPerish(ActorBase* collider) override;
		EventType GetPersistentType() const override;
		void GetPersistentParams(std::uint8_t (&params)[SpawnParamsSize]) const override;
		void OnPersistState(ActorStateArchive& ar) override;

	private:
		static constexpr float DefaultSpeed = TicksPerFrame;
		/** @brief Health of a lizard that has just lost its copter, the shot that knocked it down has already taken one */
		static constexpr std::int32_t FallingHealth = 3;

		std::uint8_t _theme;
		bool _stuck;
		bool _isFalling;
	};
}