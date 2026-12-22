#pragma once

#include "../ActorBase.h"

namespace Jazz2::Actors::Environment
{
	/**
		@brief Bomb
		
		Hazard that sits in the level for a short time before detonating on its own, or at once when
		a player touches it. The blast throws any nearby player away, but it doesn't hurt.
	*/
	class Bomb : public ActorBase
	{
		DEATH_RUNTIME_OBJECT(ActorBase);

	public:
		/** @brief Creates a new instance */
		Bomb();

		bool OnHandleCollision(ActorBase* other) override;

		/** @brief Preloads all assets required by this actor */
		static void Preload(const ActorActivationDetails& details);

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;
		void OnUpdateHitbox() override;
		bool OnPerish(ActorBase* collider) override;
		EventType GetPersistentType() const override;
		void GetPersistentParams(std::uint8_t (&params)[SpawnParamsSize]) const override;
		void OnPersistState(ActorStateArchive& ar) override;

	private:
		/** @brief Frames until it goes off on its own */
		static constexpr float FuseTime = 106.0f * 60.0f / 70.0f;
		/** @brief Distance in px the blast throws players within */
		static constexpr float BlastReach = 100.0f;

		float _timeLeft;
		std::uint8_t _theme;
	};
}