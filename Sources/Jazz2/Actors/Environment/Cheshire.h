#pragma once

#include "../ActorBase.h"
#include "../../../nCine/Base/FrameTimer.h"

namespace Jazz2::Actors::Environment
{
	/**
		@brief Cheshire cat

		Grinning cat that appears and vanishes depending on how close a player is. One kind is only a decoration
		that hides from the player. The other one shows itself to a player who comes near, takes a player who
		touches it for a ride straight up and then flies away.
	*/
	class Cheshire : public ActorBase
	{
		DEATH_RUNTIME_OBJECT(ActorBase);

	public:
		/** @brief Creates a new instance */
		Cheshire();
		~Cheshire();

		bool OnHandleCollision(ActorBase* other) override;

		/** @brief Preloads all assets required by this actor */
		static void Preload(const ActorActivationDetails& details);

		/** @brief Lets go of the player it carries, who keeps its speed, or a bit more after a press of Jump */
		void Release(Player* player);

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;
		void OnAnimationFinished() override;
		bool OnTileDeactivated() override;
		void OnPersistState(ActorStateArchive& ar) override;

	private:
		// Measured in the original, distances in px, times in frames and speeds in px per frame
		static constexpr float TicksPerFrame = 70.0f / FrameTimer::FramesPerSecond;
		static constexpr float CarrierRange = 90.5f;
		static constexpr float DecorationRange = 96.0f;
		static constexpr float CarrierCheckInterval = 8.0f / TicksPerFrame;
		static constexpr float DecorationMinVisibleTime = 140.0f / TicksPerFrame;
		static constexpr float FreeTime = 4.0f * FrameTimer::FramesPerSecond;
		static constexpr float BlinkTime = 1.0f * FrameTimer::FramesPerSecond;
		static constexpr float RiseAcceleration = 1.0f / 64.0f * TicksPerFrame * TicksPerFrame;
		static constexpr float HangDistance = 39.5f;
		static constexpr float JumpOffSpeed = 0.875f * TicksPerFrame;

		enum class Phase : std::uint8_t {
			Visible,
			Vanishing,
			Invisible,
			Appearing,
			Carrying,
			FlyingOff
		};

		// Time in the current phase, but the time since it was taken once it has carried a player
		float _age;
		float _rideTime;
		Phase _phase;
		bool _isCarrier;
		// The rider of a restored one hangs below it, but isn't carried yet
		bool _awaitsRider;

		void SetPhase(Phase phase);
		void RefreshPhaseAnimation();
		void Rise(float timeMult);
		void CarryPlayer(Player* player, float timeMult);
		bool IsPlayerNear();
	};
}