#pragma once

#include "EnemyBase.h"

namespace Jazz2::Actors::Enemies
{
	/**
		@brief Turtle shell
		
		Empty shell left behind when a @ref Turtle is knocked out of it, sliding along the ground until
		it slowly stops and turning back at walls. While moving it bowls over other enemies, shells, and
		crates in its path. A shot sends it off again at its own speed, only fire and blasts destroy it.
	*/
	class TurtleShell : public EnemyBase
	{
		DEATH_RUNTIME_OBJECT(EnemyBase);

	public:
		/** @brief Creates a new instance */
		TurtleShell();

		/** @brief Preloads all assets required by this actor */
		static void Preload(const ActorActivationDetails& details);

		float GetAttackProtectionTime(bool isSpecialMove) const override {
			return 70.0f / TicksPerFrame;
		}

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;
		void OnUpdateHitbox() override;
		bool OnPerish(ActorBase* collider) override;
		bool OnHandleCollision(ActorBase* other) override;
		void OnHitFloor(float timeMult) override;
		EventType GetPersistentType() const override;
		void GetPersistentParams(std::uint8_t (&params)[SpawnParamsSize]) const override;
		void OnPersistState(ActorStateArchive& ar) override;

	private:
		/** @brief Health it has again after each shot that isn't fire */
		static constexpr std::int32_t MendedHealth = 3;
		/** @brief Share of the speed kept each original tick, in water on both axes */
		static constexpr float SpeedKeptPerTick = 63.0f / 64.0f;
		static constexpr float WaterSpeedKeptPerTick = 7.0f / 8.0f;
		/** @brief Slowest speed at which a wall turns it back */
		static constexpr float MinBounceSpeed = 0.05f;
		/** @brief Highest step it slides onto, anything higher is a wall */
		static constexpr float MaxStepHeight = 14.0f;

		float _lastAngle;
		std::uint8_t _theme;
	};
}