#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../ActorBase.h"
#include "StateInterpolationBuffer.h"
#include "../Collectibles/CollectibleBase.h"
#include "../../PlayerType.h"
#include "../../ShieldType.h"

namespace Jazz2::Actors::Multiplayer
{
	/**
		@brief How the server shows an object, see @ref RemoteActor::SyncAnimationWithServer()

		An object can stop its animation on a frame, change how long it lasts or start it again, so its state alone
		isn't enough to show the same on the clients.
	*/
	struct RemotedAnimation {
		/** @brief The longest an animation can last in milliseconds */
		static constexpr std::uint32_t MaxDurationMs = 600000;

		/** @brief State of the animation or the transition */
		AnimState State;
		/** @brief Frame that was shown when it was sent */
		std::uint32_t Frame;
		/** @brief How long the animation lasts in milliseconds, 0 if as long as its metadata say */
		std::uint32_t DurationMs;
		/** @brief Changes whenever an animation is started, see @ref ActorBase::ActorRenderer::AnimStarts */
		std::uint8_t Starts;
		/** @brief Whether it's shown only once */
		bool IsTransition;
		/** @brief Rotation in radians */
		float Rotation;
		/** @brief Horizontal scale */
		float ScaleX;
		/** @brief Vertical scale */
		float ScaleY;
		/** @brief Opacity */
		float Alpha;
		/** @brief Renderer type */
		ActorRendererType RendererType;
	};

	/**
		@brief Remote object in online session
		
		A generic actor whose transform, animation and miscellaneous state are synchronized from a remote authority
		(the server). It has no gameplay logic of its own; the received position is buffered and interpolated on the
		receiving side to smooth out network delay.
	*/
	class RemoteActor : public ActorBase
	{
		DEATH_RUNTIME_OBJECT(ActorBase);

	public:
		/** @brief Creates a new instance */
		RemoteActor();
		~RemoteActor();

		/**
		 * @brief Creates the remote representation for an actor with the specified metadata
		 *
		 * Most actors are covered by the generic synchronization, but some render through something else than
		 * their own sprite (e.g., locally-spawned particles), which has to be replayed on the receiving side by
		 * a specialized subclass. This factory picks the right one from the metadata path the server sent.
		 */
		static std::shared_ptr<RemoteActor> Create(StringView metadataPath);

		/** @brief Initializes the actor from metadata received from the server */
		virtual void AssignMetadata(std::uint8_t flags, ActorState state, StringView path, AnimState anim, float rotation, float scaleX, float scaleY, ActorRendererType rendererType, DrawableNode::BlendingPreset blendingPreset);
		/** @brief Sets the per-player recolor (0 = none); reloads the sprites indexed and (re)applies the palette */
		void SetPlayerColor(std::uint32_t furColor);
		/** @brief Changes the metadata (e.g., on character change), keeping the current recolor applied */
		void ChangeMetadata(StringView path);
		/** @brief Synchronizes the position with the server, @p sentTime is when the actor was there, see @ref StateInterpolationBuffer::Now() */
		void SyncPositionWithServer(Vector2f pos, std::int64_t sentTime);
		/** @brief The same, but the actor jumped there at the time, nothing is shown between both places */
		void WarpPositionWithServer(Vector2f pos, std::int64_t sentTime);
		/** @brief Synchronizes the animation and transform with the server, on the main thread only (it may switch the shader) */
		void SyncAnimationWithServer(const RemotedAnimation& animation, bool isPaused);
		/** @brief Synchronizes miscellaneous state flags with the server */
		void SyncMiscWithServer(std::uint8_t flags);
		/**
		 * @brief Synchronizes the emitted lights with the server
		 *
		 * @param lights    Lights to emit, positioned relative to the actor
		 * @param hasSwarm  Whether a level script gave it the swarm of lights of an illuminated collectible
		 */
		void SyncLightsWithServer(ArrayView<const LightEmitter> lights, bool hasSwarm);
		/** @brief Sets the active shield shown around this remote player (synced from the server) */
		void SetShield(ShieldType shieldType, float timeLeft);
		/**
		 * @brief Attaches a decoration that follows this remote player, or detaches it with `nullptr`
		 *
		 * Used for the lizard copter a player hangs on. It's a separate actor that the server destroys as soon as it
		 * is mounted (see @ref Player::SetModifier()), so the reference kept here is what keeps it alive and drawn.
		 */
		void SetModifierDecor(std::shared_ptr<ActorBase> decor);
		/** @brief Starts (or ends with zero) the sugar rush of this remote player, whose star trail is replayed locally */
		void SetSugarRush(float timeLeft);
		/** @brief Returns the character of a remote player by its metadata */
		PlayerType GetPlayerType() const;
		/** @brief Returns how fast the actor moves as it's shown, in pixels per frame */
		Vector2f GetShownSpeed() const {
			return _shownSpeed;
		}
		/** @brief Returns the row of the shared palette texture with the colors of a remote player, -1 if it has none */
		std::int32_t GetPaletteOffset() const {
			return _paletteOffset;
		}
		/** @brief Hides the actor and the name of a remote player while a level script draws it */
		void SetHiddenByScript(bool isHidden, bool isNameHidden);
		/** @brief Returns whether the name of a remote player is shown, it isn't if the player can't be seen for longer than it blinks */
		bool IsNameShown() const {
			return (!_isNameHiddenByScript && _hiddenTime < MaxBlinkTime);
		}
		/** @brief Keeps the position interpolated also while the sprite is hidden, something else is drawn by it */
		void SetAlwaysInterpolated(bool value) {
			_alwaysInterpolate = value;
		}
		/**
		 * @brief Shows the actor as a shot for somebody who plays
		 *
		 * A shot that flies straight is shown where it is now and not later as the other actors, so it leaves the gun sooner
		 * and reaches what it hits when it's hit. One that bounces has to be shown later, so it also leaves the gun later.
		 */
		void ShowAsShot(StringView metadataPath);

	protected:
#ifndef DOXYGEN_GENERATING_OUTPUT
		static constexpr float MaxBlinkTime = 30.0f;

		StateInterpolationBuffer _stateBuffer;
		Vector2f _shownSpeed;
		float _hiddenTime;
		AnimState _lastAnim;
		// Start of the animation shown last, -1 if the server hasn't sent any yet
		std::int32_t _lastAnimStarts;
		bool _isTransitionShown;
		bool _isAttachedLocally;
		// Set by subclasses that replay the actor's visuals themselves (the sprite stays draw-disabled): keeps
		// position interpolation active, which is otherwise collapsed on every push while the renderer is hidden,
		// making the position only step at (coinciding) packet arrivals instead of moving smoothly
		bool _alwaysInterpolate;
		// See SetHiddenByScript()
		bool _isHiddenByScript;
		bool _isNameHiddenByScript;
		// See ShowAsShot()
		bool _isShownAhead;
		bool _isRevealedLater;
		// Positions of a shot received so far, no more than two are counted
		std::uint8_t _shotPositions;
		// When a shot that is revealed later leaves the gun, 0 if it isn't about to
		std::int64_t _revealTime;
		std::uint32_t _furColor;
		// Allocated palette offset into the shared palette texture for this player's recolor (-1 = none)
		std::int32_t _paletteOffset;
		// Blending mode the object draws itself with on the server, kept because it has to be re-applied
		// whenever the sprite's shader changes (see ApplyBlendingPreset())
		DrawableNode::BlendingPreset _blendingPreset;
		// Active shield shown around this player (synced from the server). The decoration is drawn in OnDraw; the
		// time decays locally, mirroring the owning player (the server only sends shield state changes).
		ShieldType _activeShield;
		float _activeShieldTime;
		std::unique_ptr<RenderCommand> _shieldRenderCommands[2];
		// Decoration attached to this player (the lizard copter it hangs on), moved along with it (synced from the server)
		std::shared_ptr<ActorBase> _modifierDecor;
		// Remaining sugar rush of this player (synced from the server, decays locally like the shield). The white
		// renderer arrives with the actor updates, but the star trail is local debris the owner spawns for itself.
		float _sugarRushLeft;
		float _sugarRushStarsTime;
		// How long this player's run-in-place pose has been up, and the spark schedule that follows from it.
		// Both are local: the charge is a pure function of that time, so nothing about the wind-up is sent and
		// counting it here gives the same number the owner has. See Player::UpdateRemoteRevUp().
		float _revUpTime;
		float _revUpSparkCooldown;
		// Lights the object emits on the server (see ActorBase::OnEmitRemotedLights()). A remote actor runs none
		// of the object's logic, so it can only replay what it was told. Positions are relative to the actor, so
		// they keep following the interpolated sprite between updates.
		SmallVector<LightEmitter, 0> _lights;
		// Swarm of lights around an illuminated collectible, seeded locally from the remoted ActorState::Illuminated or
		// from what comes with the lights - it's decoration nobody can tell apart from the server's own
		Collectibles::CollectibleBase::IlluminateLights _illuminateLights;
#endif

		Task<bool> OnActivatedAsync(const ActorActivationDetails& details) override;
		void OnUpdate(float timeMult) override;
		bool OnDraw(RenderQueue& renderQueue) override;
		void OnEmitLights(SmallVectorImpl<LightEmitter>& lights) override;
		void OnAttach(ActorBase* parent) override;
		void OnDetach(ActorBase* parent) override;

		// Allocates/updates/releases this player's palette row from _furColor and selects it on the renderer
		void RefreshColorPalette();
		// (Re)applies the synchronized blending mode. Assigning a shader to the sprite's material - which a
		// renderer type change and every recolor do - resets the blending factors to that shader's own default,
		// so anything not drawn with plain alpha blending has to set them again afterwards.
		void ApplyBlendingPreset();
	};
}

#endif