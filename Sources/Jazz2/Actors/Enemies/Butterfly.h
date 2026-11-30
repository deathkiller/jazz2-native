#pragma once

#include "EnemyBase.h"
#include "WaypointFlight.h"

namespace Jazz2::Actors::Enemies
{
	/**
		@brief Butterfly

		Enemy the original game hides, brought to life by JJ2+. It flies in a straight line through walls, steered by
		the original events of the tiles it enters (see @ref WaypointFlight). Defeated by a single hit.
	*/
	class Butterfly : public EnemyBase
	{
		DEATH_RUNTIME_OBJECT(EnemyBase);

	public:
		/** @brief Creates a new instance */
		Butterfly();

		/** @brief Preloads all assets required by this actor */
		static void Preload(const ActorActivationDetails& details);

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;
		bool OnPerish(ActorBase* collider) override;
		void OnSerializeState(Stream& dest) override;
		void OnDeserializeState(Stream& src) override;

	private:
		WaypointFlight _flight;

		void UpdateFrame();
	};
}
