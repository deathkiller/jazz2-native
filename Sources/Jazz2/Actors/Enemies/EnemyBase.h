#pragma once

#include "../ActorBase.h"
#include "../../Direction.h"

namespace Jazz2::Actors::Enemies
{
	/**
		@brief Base class of an enemy
		
		Base for hostile creatures that hurt the player on contact. It provides the behavior shared by all enemies:
		collisions with the player and player shots, taking damage, freezing, awarding score, dropping random
		collectibles on death, and the white-mask hit-blinking effect.
	*/
	class EnemyBase : public ActorBase
	{
		DEATH_RUNTIME_OBJECT(ActorBase);

	public:
		/** @brief Creates a new instance */
		EnemyBase();

		/** @brief Whether the enemy should collide with player shots */
		bool CanCollideWithShots;

		bool OnHandleCollision(ActorBase* other) override;
		bool CanCauseDamage(ActorBase* collider) override;

		/** @brief Returns the speed a player it hurts is thrown with, zero for a plain hit */
		virtual Vector2f GetContactThrowSpeed() const {
			return Vector2f::Zero;
		}
		/** @brief Returns `true` if a TNT blast takes only one point of health however close it is */
		virtual bool TakesSingleBlastDamage() const {
			return false;
		}
		/** @brief Returns how much health a player it hurts loses */
		virtual std::int32_t GetContactDamage() const {
			return 1;
		}
		/** @brief Returns how long a player is protected after a stomp or a special move that hit it, in frames */
		virtual float GetAttackProtectionTime(bool isSpecialMove) const {
			return (isSpecialMove ? 0.0f : 70.0f / TicksPerFrame);
		}
		/** @brief Returns `true` if it hurts also a player that is stomping or doing a special move */
		virtual bool HurtsAttackingPlayer() const {
			return GetState(ActorState::IsInvulnerable);
		}

		/** @brief Whether the enemy can hurt player */
		bool CanHurtPlayer() const {
			return (_canHurtPlayer && _frozenTimeLeft <= 0.0f);
		}

		/** @brief Takes health for a shot or a blast, a frozen enemy loses more and thaws */
		void TakeHit(std::int32_t damage, ActorBase* collider);
		/** @brief Makes an enemy that came out of @p parent leave random drops as if the level placed it, if the parent did */
		void InheritRandomDrop(const EnemyBase& parent) {
			_inheritsDrop = parent.CanMakeRandomDrop();
		}

		/** @brief Returns the score awarded for destroying the enemy */
		std::uint32_t GetScoreValue() const {
			return _scoreValue;
		}
		/** @brief Sets the score awarded for destroying the enemy */
		void SetScoreValue(std::uint32_t value) {
			_scoreValue = value;
		}

	protected:
		/** @brief Number of original 70 Hz game ticks in one 60 Hz frame, converts measured per-tick values */
		static constexpr float TicksPerFrame = 70.0f / 60.0f;

#ifndef DOXYGEN_GENERATING_OUTPUT
		// Hide these members from documentation before refactoring
		bool _canHurtPlayer;
		std::uint32_t _scoreValue;
#endif

		void OnUpdate(float timeMult) override;
		void OnHealthChanged(ActorBase* collider) override;
		bool OnPerish(ActorBase* collider) override;
		void OnPersistState(ActorStateArchive& ar) override;

		/** @brief Awards the enemy's score value to the collider (or its owner) */
		void AddScoreToCollider(ActorBase* collider);
		/** @brief Sets the enemy's health scaled by the current game difficulty */
		virtual void SetHealthByDifficulty(std::int32_t health);
		/** @brief Snaps the enemy onto the ground below it */
		void PlaceOnGround();
		/**
		 * @brief Returns whether the enemy can walk on without reaching a wall, a ledge or @ref EventType::AreaStopEnemy
		 *
		 * @param distance		How far its hitbox must be able to move, negative to the left
		 * @param looksBehind	Whether a tile behind it can make it ignore @ref EventType::AreaStopEnemy, as most walkers do
		 */
		bool CanWalkOn(float distance, bool looksBehind = true);
		/** @brief Turns the enemy around if it can't walk on the way it faces, returns `true` if it did */
		bool TurnAroundIfBlocked(float timeMult, bool looksBehind = true);
		/** @brief Updates @p isStop if a tile is placed at the position, the original reads no event without one */
		void ReadStopEnemy(float x, float y, bool& isStop) const;
		/** @brief Returns the nearest living player within the squared distance or `nullptr`, optionally with its squared distance */
		Player* FindNearestPlayer(float maxDistanceSqr, float* distanceSqr = nullptr) const;
		/** @brief Returns `true` in single player and cooperation, where the harder hits and the random drops apply */
		bool IsCooperative() const;
		/** @brief Returns the difficulty as a number, 0 for Easy, 1 for Normal and 2 for Hard */
		std::int32_t GetDifficultyIndex() const;
		/** @brief Returns the original's ticks elapsed in the level, the same for every actor */
		std::int32_t GetElapsedTicks() const;
		/** @brief Returns @p pos kept above the water surface, for an enemy that can't fly into the water */
		Vector2f ClampAboveWater(Vector2f pos) const;
		/** @brief Returns the sine of an angle in 1024 steps per turn, as the original's table */
		static float Sin1024(std::int32_t angle);
		/** @brief Randomly spawns a drop (collectible) for the player who shot the enemy, before its score is given */
		void TryGenerateRandomDrop(ActorBase* collider);
		/** @brief Returns the health a hit of @p damage takes when the enemy is frozen */
		virtual std::int32_t GetFrozenHitDamage(std::int32_t damage) const {
			return std::max<std::int32_t>(damage, 3);
		}
		/** @brief Starts the white-mask blinking effect */
		void StartBlinking();
		/** @brief Advances the blinking effect */
		void HandleBlinking(float timeMult);

	private:
		/** @brief Height above its feet at which a walking enemy looks for a wall */
		static constexpr std::int32_t WallProbeHeight = 16;

		float _blinkingTimeout;
		/** @brief Solid row a walking enemy looks for walls and ledges from, the lowest one it walked on */
		std::int32_t _walkFloorY;
		bool _inheritsDrop;

		bool CanMakeRandomDrop() const;
		float GetTurnLookAhead() const;
	};
}