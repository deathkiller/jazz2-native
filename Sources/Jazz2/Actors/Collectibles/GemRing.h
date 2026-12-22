#pragma once

#include "CollectibleBase.h"

namespace Jazz2::Actors::Collectibles
{
	/**
		@brief Gem ring

		A rotating ring of gems or of other collectibles from JJ2. Coming close to its center collects every piece
		of it at once, each is worth the same as if it was collected alone.
	*/
	class GemRing : public CollectibleBase
	{
		DEATH_RUNTIME_OBJECT(CollectibleBase);

	public:
		/** @brief Creates a new instance */
		GemRing();

		/** @brief Preloads all assets required by this actor */
		static void Preload(const ActorActivationDetails& details);

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;
		void OnUpdateHitbox() override;
		void OnPersistState(ActorStateArchive& ar) override;
		bool OnDraw(RenderQueue& renderQueue) override;

		void OnCollect(Player* player) override;

	private:
#ifndef DOXYGEN_GENERATING_OUTPUT
		// Doxygen 1.12.0 outputs also private structs/unions even if it shouldn't
		struct ChainPiece {
			Vector2f Pos;
			float Angle;
			float Scale;
			std::unique_ptr<RenderCommand> Command;
		};
#endif

		// Distance of the player from the center the ring is collected from
		static constexpr float Reach = 64.0f;
		// Rotation per frame for the speed of 1, it's 1/1024 of a turn per tick of the original
		static constexpr float SpeedUnit = (fTwoPi / 1024.0f) * (70.0f / 60.0f);
		// How fast the ring gets bigger and smaller
		static constexpr float PulseSpeed = 8.0f * SpeedUnit;

		float _speed;
		float _phase;
		bool _collected;
		// Gems are the most common content, they are given all at once
		bool _isGem;
		std::uint8_t _gemType;
		std::int32_t _count;
		float _collectedPhase;
		// What the pieces are, it isn't in the level
		std::shared_ptr<ActorBase> _content;

		SmallVector<ChainPiece, 0> _pieces;
	};
}