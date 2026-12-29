#pragma once

#include "../Enemies/EnemyBase.h"

namespace Jazz2::Actors::Solid
{
	/**
		@brief Spike ball
		
		A hazardous spiked ball hanging from a chain that swings or circles back and forth, hurting the player
		on contact. It is invulnerable and acts as a moving environmental hazard to be avoided.
	*/
	class SpikeBall : public Enemies::EnemyBase
	{
		DEATH_RUNTIME_OBJECT(Enemies::EnemyBase);

	public:
		/** @brief Creates a new instance */
		SpikeBall();

		/** @brief Preloads all assets required by this actor */
		static void Preload(const ActorActivationDetails& details);

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;
		void OnUpdateHitbox() override;
		void OnPersistState(ActorStateArchive& ar) override;
		bool OnDraw(RenderQueue& renderQueue) override;

	private:
#ifndef DOXYGEN_GENERATING_OUTPUT
		// Doxygen 1.12.0 outputs also private structs/unions even if it shouldn't
		struct ChainPiece {
			Vector2f Pos;
			float Scale;
			std::unique_ptr<RenderCommand> Command;
		};
#endif

		// Radians a frame for a unit of the speed parameter of the event, 1/1024 of a turn a tick as in JJ2 (measured)
		static constexpr float SpeedUnit = 6.28318531f / 1024.0f * 70.0f / 60.0f;

		bool _shade;
		float _speed;
		bool _isSwing;
		float _phase;
		// See MovingPlatform::_startPhase
		float _startPhase;
		Vector2f _originPos;
		std::uint16_t _originLayer;

		SmallVector<ChainPiece, 0> _pieces;

		Vector2f GetPhasePosition(std::int32_t distance, float* scale);
	};
}