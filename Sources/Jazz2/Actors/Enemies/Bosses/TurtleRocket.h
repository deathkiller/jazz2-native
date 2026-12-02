#pragma once

#include "BossBase.h"
#include "../WaypointFlight.h"

namespace Jazz2::Actors::Bosses
{
	/**
		@brief Rocket Turtle (boss)

		Boss the original game hides: a turtle on a rocket. It's invisible until the boss is activated and it doesn't
		hurt on touch, it can only be shot. With a speed (JJ2+) it flies at once, steered by the original events of the
		tiles it enters as a butterfly is (see @ref Enemies::WaypointFlight). Without one it waits a few seconds, then
		goes after the farthest of the original Area ID events it finds around itself, taking each one out of the
		level, as in the original game.
	*/
	class TurtleRocket : public BossBase
	{
		DEATH_RUNTIME_OBJECT(BossBase);

	public:
		/** @brief Creates a new instance */
		TurtleRocket();

		/** @brief Preloads all assets required by this actor */
		static void Preload(const ActorActivationDetails& details);

		bool OnActivatedBoss() override;

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnPersistState(ActorStateArchive& ar) override;
		void OnUpdate(float timeMult) override;
		bool OnPerish(ActorBase* collider) override;

	private:
		enum class State {
			Dormant,
			Waiting,
			Flying,
			FlyingByWaypoints
		};

		State _state;
		std::uint8_t _endText;
		std::uint8_t _speed;
		std::uint8_t _heading;
		// Part of a tick left over from the last frame, and ticks since activation
		float _ticks;
		std::int32_t _counter;
		std::int32_t _phase;
		AnimState _anim;
		// -1 while it flew up last, 1 while down, 0 before either (see AdvanceTickByWaypoints())
		std::int32_t _vertical;
		Vector2f _speedPerTick;
		Vector2f _target;
		Enemies::WaypointFlight _flight;

		void ScanForWaypoints();
		void UpdateFlight(float ticks);
		void AdvanceTick(bool wantsUp);
		void AdvanceTickByWaypoints();
		void SetAnimationIfChanged(AnimState anim);
	};
}
