#pragma once

#include "../ActorBase.h"

namespace Jazz2::Actors::Environment
{
	/**
		@brief Checkpoint
		
		Mid-level marker that the player activates by touching it, saving the spot as the
		respawn position. After dying, the rabbit reappears at the last activated checkpoint
		instead of the level start.
	*/
	class Checkpoint : public ActorBase
	{
		DEATH_RUNTIME_OBJECT(ActorBase);

	public:
		/** @brief Creates a new instance */
		Checkpoint();

		bool OnHandleCollision(ActorBase* other) override;

		/** @brief Preloads all assets required by this actor */
		static void Preload(const ActorActivationDetails& details);

		/** @brief Returns `true` once a player activated it */
		bool IsActivated() const {
			return _activated;
		}
		/** @brief Returns `true` while it plays its activation */
		bool IsActivating() const;
		/** @brief Activates it for a player, who respawns there then */
		void Activate(Player* player);
		/** @brief Makes it inactive again, so a player can activate it again */
		void Reset();

	protected:
		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdateHitbox() override;
		void OnSerializeState(Stream& dest) override;
		void OnDeserializeState(Stream& src) override;

	private:
		std::uint8_t _theme;
		bool _activated;
	};
}