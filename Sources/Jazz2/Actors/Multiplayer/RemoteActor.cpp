#include "RemoteActor.h"

#if defined(WITH_MULTIPLAYER)

#include "RemoteElectroShot.h"
#include "RemoteExplosion.h"
#include "RemoteLaserBeam.h"
#include "RemoteThunderbolt.h"
#include "RemoteTracedShot.h"
#include "../../ContentResolver.h"
#include "../../ILevelHandler.h"
#include "../Player.h"
#include "../../../nCine/Base/Random.h"
#include "../../../nCine/Graphics/RenderQueue.h"

namespace Jazz2::Actors::Multiplayer
{
	namespace
	{
		// Recoloring uses a per-character palette scheme; a remote player's character is identified by the metadata
		// path the server sent (the only signal a RemoteActor has). Only the character matters here, not the morph.
		PlayerType GetPlayerTypeFromMetadataPath(StringView path)
		{
			// _metadata->Path uses native separators (backslashes on Windows), so pull out the file name with the
			// separator-aware helper instead of matching a hard-coded "Interactive/PlayerX" literal - that never
			// matched on Windows and made every remote player fall back to Jazz's recolor scheme (wrong/default fur).
			StringView fileName = fs::GetFileName(path);
			if (fileName == "PlayerLori"_s) {
				return PlayerType::Lori;
			} else if (fileName == "PlayerSpaz"_s) {
				return PlayerType::Spaz;
			} else if (fileName == "PlayerFrog"_s) {
				return PlayerType::Frog;
			} else if (fileName == "PlayerBird"_s) {
				return PlayerType::Bird;
			} else if (fileName == "PlayerBird2"_s) {
				return PlayerType::Bird2;
			} else {
				return PlayerType::Jazz;
			}
		}

		// A bird keeps its own colors, as on the owner's side (see Player::GetEffectiveFurColor()), so it's loaded
		// as the owner loads it - not indexed - and drawn with no palette
		bool IsRecolored(PlayerType playerType, std::uint32_t furColor)
		{
			return (furColor != 0 && playerType != PlayerType::Bird && playerType != PlayerType::Bird2);
		}
	}

	RemoteActor::RemoteActor()
		: _shownSpeed(Vector2f::Zero), _hiddenTime(0.0f), _lastAnim(AnimState::Idle), _lastAnimStarts(-1), _isTransitionShown(false),
			_isAttachedLocally(false), _alwaysInterpolate(false), _isHiddenByScript(false), _isNameHiddenByScript(false), _isShownAhead(false),
			_isRevealedLater(false), _shotPositions(0), _revealTime(0), _furColor(0), _paletteOffset(-1), _blendingPreset(DrawableNode::BlendingPreset::Alpha),
			_activeShield(ShieldType::None), _activeShieldTime(0.0f), _sugarRushLeft(0.0f), _sugarRushStarsTime(0.0f),
			_revUpTime(0.0f), _revUpSparkCooldown(0.0f)
	{
	}

	std::shared_ptr<RemoteActor> RemoteActor::Create(StringView metadataPath)
	{
		// Actors that render through something else than their own sprite need a specialized representation
		// that replays those visuals on the receiving side; everything else is a generic remote actor
		if (metadataPath == "Weapon/Electro"_s) {
			return std::make_shared<RemoteElectroShot>();
		}
		if (metadataPath == "Weapon/Thunderbolt"_s) {
			return std::make_shared<RemoteThunderbolt>();
		}
		if (metadataPath == "Weapon/Blaster"_s) {
			return std::make_shared<RemoteTracedShot>(RemoteTracedShot::Kind::Tracer);
		}
		if (metadataPath == "Weapon/Seeker"_s || metadataPath == "Weapon/RF"_s) {
			return std::make_shared<RemoteTracedShot>(RemoteTracedShot::Kind::Trail);
		}
		if (metadataPath == "Weapon/Toaster"_s) {
			return std::make_shared<RemoteTracedShot>(RemoteTracedShot::Kind::Flame);
		}
		if (metadataPath == "Weapon/ShieldLightning"_s) {
			return std::make_shared<RemoteTracedShot>(RemoteTracedShot::Kind::Plasma);
		}
		if (metadataPath == "Weapon/ShieldLaser"_s) {
			return std::make_shared<RemoteLaserBeam>();
		}
		if (metadataPath == "Common/Explosions"_s) {
			return std::make_shared<RemoteExplosion>();
		}

		return std::make_shared<RemoteActor>();
	}

	RemoteActor::~RemoteActor()
	{
		// Release the shared palette offset back to the pool when the remote player disconnects/despawns
		if (_paletteOffset >= 0) {
			ContentResolver::Get().ReleasePaletteOffset(_paletteOffset);
			_paletteOffset = -1;
		}
	}

	void RemoteActor::RefreshColorPalette()
	{
		auto& resolver = ContentResolver::Get();
		if (resolver.IsHeadless()) {
			return;
		}

		// Acquire the new (shared, reference-counted) palette before releasing the old one, so an unchanged fur color
		// keeps its slot; players with the same color and character share a single palette
		PlayerType playerType = GetPlayerType();
		std::int32_t newOffset = (IsRecolored(playerType, _furColor) ? resolver.AcquirePaletteOffset(_furColor, playerType) : -1);
		if (_paletteOffset >= 0) {
			resolver.ReleasePaletteOffset(_paletteOffset);
		}
		_paletteOffset = newOffset;
		_renderer.SetPalette(_paletteOffset);

		// Selecting a palette switches the sprite to (or away from) the palette-aware shader, which takes the
		// material's blending factors with it
		ApplyBlendingPreset();
	}

	void RemoteActor::ApplyBlendingPreset()
	{
		_renderer.SetBlendingPreset(_blendingPreset);
	}

	Task<bool> RemoteActor::OnActivatedAsync(const ActorActivationDetails& details)
	{
		SetState(ActorState::PreserveOnRollback, true);
		SetState(ActorState::CanBeFrozen | ActorState::CollideWithTileset | ActorState::ApplyGravitation, false);

		_stateBuffer.Reset(Vector2f(details.Pos.X, details.Pos.Y), StateInterpolationBuffer::Now());

		async_return true;
	}

	void RemoteActor::OnUpdate(float timeMult)
	{
		_hiddenTime = (_renderer.IsDrawEnabled() ? 0.0f : _hiddenTime + timeMult);

		if (!_isAttachedLocally) {
			Vector2f previousPos = _pos;
			std::int64_t now = StateInterpolationBuffer::Now();
			if (_revealTime != 0 && now >= _revealTime) {
				_revealTime = 0;
				_renderer.SetDrawEnabled(true);
			}

			Vector2f pos;
			if (_isShownAhead) {
				MoveInstantly(_stateBuffer.Extrapolate(now), MoveType::Absolute | MoveType::Force);
			} else if (_stateBuffer.Sample(now - StateInterpolationBuffer::ServerDelay, pos)) {
				MoveInstantly(pos, MoveType::Absolute | MoveType::Force);
			}
			if (timeMult > 0.0f) {
				_shownSpeed = (_pos - previousPos) / timeMult;
			}
		}

		if (_modifierDecor != nullptr) {
			// Glued to the interpolated position, and the renderer is refreshed right away, because the decoration
			// may already have updated itself earlier in this frame
			_modifierDecor->MoveInstantly(_pos, MoveType::Absolute | MoveType::Force);
			_modifierDecor->UpdateRendererPosition();
		}

		_illuminateLights.OnUpdate(timeMult);

		// Shield time decays locally (the server sends only state changes, not per-frame expiry), so the decoration
		// fades out on remote players just like on the owning player
		if (_activeShieldTime > 0.0f) {
			_activeShieldTime -= timeMult;
			if (_activeShieldTime <= 0.0f) {
				_activeShield = ShieldType::None;
				_activeShieldTime = 0.0f;
			}
		}

		// Same timing as Player::OnUpdateTimers(), an early end is sent by the server
		if (_sugarRushLeft > 0.0f) {
			_sugarRushLeft -= timeMult;
			if (_sugarRushLeft > 0.0f) {
				_sugarRushStarsTime -= timeMult;
				if (_sugarRushStarsTime <= 0.0f) {
					_sugarRushStarsTime = Random().FastFloat(2.0f, 8.0f);
					Player::SpawnSugarRushStar(_levelHandler, _metadata, _pos, _renderer.GetLayer());
				}
			}
		}

		// The run-in-place, on the same footing as the shield and the sugar rush above: the server sends the
		// *pose* and nothing else, so a remote player showed the wind-up at the animation's own flat speed and
		// threw no sparks - reported as "the animation looks correct but the speed isn't". Nothing needs to be
		// sent to fix it. The charge is a pure function of how long the wind-up has been running, so counting
		// the frames the pose has been up here yields the same number the owner computes, not an estimate of
		// it - see Player::UpdateRemoteRevUp().
		//
		// Keyed on what is actually drawn, transition included: the wind-up has a start animation played over
		// the top, and a remote actor is sent whichever of the two is on screen.
		AnimState drawnState = (_currentTransition != nullptr ? _currentTransition->State
			: (_currentAnimation != nullptr ? _currentAnimation->State : _lastAnim));
		if ((drawnState & AnimState::RevUp) == AnimState::RevUp && _metadata != nullptr) {
			float speedUp = Player::UpdateRemoteRevUp(_levelHandler, _metadata, _pos, _renderer.GetLayer(),
				IsFacingLeft(), timeMult, _revUpTime, _revUpSparkCooldown);
			// Only over the looping pose. The start animation is a transition with a length of its own, and
			// writing the duration while one is playing is what once left the owner's own wind-up frozen on
			// frame 0 - see the same guard in Player::UpdateRevUp().
			if (_currentTransition == nullptr && _currentAnimation != nullptr) {
				_renderer.AnimDuration = _currentAnimation->AnimDuration / speedUp;
			}
		} else if (_revUpTime > 0.0f) {
			_revUpTime = 0.0f;
			_revUpSparkCooldown = 0.0f;
		}

		ActorBase::OnUpdate(timeMult);
	}

	bool RemoteActor::OnDraw(RenderQueue& renderQueue)
	{
		if (_isHiddenByScript) {
			return true;
		}

		// Remote players carry the same shield decoration as the local player; reuse the shared renderer so it looks
		// identical. Skipped for non-player remote actors, which never receive a shield (and lack the shield anims).
		if (_activeShield != ShieldType::None && _metadata != nullptr) {
			Player::DrawShield(renderQueue, _activeShield, _activeShieldTime, _metadata,
				_levelHandler->GetElapsedFrames(), _pos, _renderer.GetLayer(), _shieldRenderCommands);
		}

		return ActorBase::OnDraw(renderQueue);
	}

	void RemoteActor::OnEmitLights(SmallVectorImpl<LightEmitter>& lights)
	{
		for (const auto& current : _lights) {
			auto& light = lights.emplace_back(current);
			light.Pos += _pos;
		}

		// The laser shield is made of lights, they're emitted locally as by the owning player
		if (_activeShield != ShieldType::None) {
			Player::EmitShieldLights(lights, _activeShield, _activeShieldTime, _levelHandler->GetElapsedFrames(), _pos);
		}

		_illuminateLights.OnEmitLights(lights, _pos);
	}

	void RemoteActor::OnAttach(ActorBase* parent)
	{
		_isAttachedLocally = true;
	}

	void RemoteActor::OnDetach(ActorBase* parent)
	{
		_isAttachedLocally = false;
	}

	void RemoteActor::AssignMetadata(std::uint8_t flags, ActorState state, StringView path, AnimState anim, float rotation, float scaleX, float scaleY, ActorRendererType rendererType, DrawableNode::BlendingPreset blendingPreset)
	{
		constexpr ActorState RemotedFlags = ActorState::Illuminated | ActorState::IsInvulnerable |
			ActorState::CollideWithOtherActors | ActorState::CollideWithSolidObjects | ActorState::IsSolidObject |
			ActorState::CollideWithTilesetReduced | ActorState::CollideWithSolidObjectsBelow | ActorState::ExcludeSimilar;

		if (!path.empty()) {
			// Load indexed sprites when this remote player has a custom color, so they can be recolored at draw time
			RequestMetadata(path, IsRecolored(GetPlayerTypeFromMetadataPath(path), _furColor));
			if (_metadata != nullptr) {
				SetAnimation(anim);
			}
			if (fs::GetFileName(path).hasPrefix("Player"_s)) {
				// A player blinks when it can't be hurt, and every warp of it is announced
				_alwaysInterpolate = true;
			}
		} else {
			// An object only a level script has, what the script drew is drawn by it instead
			_alwaysInterpolate = true;
		}
		// Track the assigned animation so the first SyncAnimationWithServer() for the same state isn't skipped as
		// "unchanged", which would otherwise leave the actor stuck in its spawn animation
		_lastAnim = anim;
		SetState((GetState() & ~RemotedFlags) | (state & RemotedFlags));

		if (GetState(ActorState::Illuminated) && _illuminateLights.IsEmpty()) {
			_illuminateLights.Create(_levelHandler->GetElapsedFrames());
		}

		// Objects that draw themselves with a non-default blending mode (additive shots, for instance) look
		// nothing like the original without it, and it isn't derivable from anything else the client receives
		_blendingPreset = blendingPreset;

		_renderer.Initialize(rendererType);
		_renderer.SetRotation(rotation);

		// Applies the blending preset too, so it has to come after Initialize()
		RefreshColorPalette();

		SyncMiscWithServer(flags);
	}

	void RemoteActor::SetPlayerColor(std::uint32_t furColor)
	{
		if (_furColor == furColor) {
			return;
		}
		_furColor = furColor;

		// Not assigned yet - AssignMetadata will pick up _furColor when it runs
		if (_metadata == nullptr) {
			return;
		}

		// Reload the current metadata with matching indexed-ness and re-resolve the animation (the metadata pointer
		// changes), then (re)apply or clear the palette
		String path = _metadata->Path;
		AnimState currentState = (_currentAnimation != nullptr ? _currentAnimation->State : _lastAnim);
		RequestMetadata(path, IsRecolored(GetPlayerTypeFromMetadataPath(path), furColor));
		_currentAnimation = nullptr;
		SetAnimation(currentState);

		RefreshColorPalette();
	}

	void RemoteActor::ChangeMetadata(StringView path)
	{
		// Keep the recolor: load indexed when colored, and (re)apply or clear the palette
		AnimState currentState = (_currentAnimation != nullptr ? _currentAnimation->State : _lastAnim);
		RequestMetadata(path, IsRecolored(GetPlayerTypeFromMetadataPath(path), _furColor));
		// The animation still points into the previous metadata, and the server sends the state again only once it
		// changes - so a morph that keeps the state (a standing rabbit turning into a bird, which is drawn in the idle
		// state too and has no transition to announce it) went on being drawn as the previous character until then.
		// A state the new character lacks falls back to its idle, and the old animation stays only if neither exists.
		GraphicResource* previousAnimation = _currentAnimation;
		_currentAnimation = nullptr;
		if (!SetAnimation(currentState) && !SetAnimation(AnimState::Idle)) {
			_currentAnimation = previousAnimation;
		}
		RefreshColorPalette();
	}

	void RemoteActor::ShowAsShot(StringView metadataPath)
	{
		_isRevealedLater = (metadataPath == "Weapon/Bouncer"_s || metadataPath == "Weapon/ShieldWater"_s);
		// The others are put down or are beams that stay at the player
		_isShownAhead = (metadataPath == "Weapon/Blaster"_s || metadataPath == "Weapon/Freezer"_s || metadataPath == "Weapon/Seeker"_s ||
			metadataPath == "Weapon/RF"_s || metadataPath == "Weapon/Toaster"_s || metadataPath == "Weapon/Pepper"_s || metadataPath == "Weapon/Electro"_s ||
			metadataPath == "Weapon/ShieldFire"_s || metadataPath == "Weapon/ShieldLightning"_s);
		if (_isRevealedLater || _isShownAhead) {
			// It's hidden while it's in the gun, but how fast it moves has to be known once it's out
			_alwaysInterpolate = true;
		}
	}

	void RemoteActor::SyncPositionWithServer(Vector2f pos, std::int64_t sentTime)
	{
		if ((_isShownAhead || _isRevealedLater) && _shotPositions < 2) {
			_shotPositions++;
			if (_shotPositions == 1) {
				// It isn't known exactly when it was where it was created
				_stateBuffer.Reset(pos, sentTime);
				return;
			}
		}

		// A permanently hidden sprite must not collapse the buffer when the actor's visuals are replayed by
		// a subclass, otherwise its position would freeze between received packets. A teleport always does.
		bool interpolate = ((_alwaysInterpolate || _renderer.IsDrawEnabled()) && !_stateBuffer.IsTeleport(pos));
		_stateBuffer.Push(pos, sentTime, interpolate);
	}

	void RemoteActor::WarpPositionWithServer(Vector2f pos, std::int64_t sentTime)
	{
		_stateBuffer.PushTeleport(pos, sentTime);
	}

	void RemoteActor::SyncAnimationWithServer(const RemotedAnimation& animation, bool isPaused)
	{
		bool isStarted = (_lastAnim != animation.State || _lastAnimStarts != std::int32_t(animation.Starts));
		_lastAnim = animation.State;
		_lastAnimStarts = animation.Starts;

		// Tried again if the metadata with the animation came only after it
		if (_metadata != nullptr && (_currentAnimation == nullptr || _currentAnimation->State != animation.State) && SetAnimation(animation.State)) {
			isStarted = true;
			_isTransitionShown = false;
		}

		if (_currentAnimation != nullptr && _currentAnimation->State == animation.State) {
			// The server says when it ends, it would start again here if that came a bit later
			if (_isTransitionShown != animation.IsTransition) {
				_isTransitionShown = animation.IsTransition;
				if (_currentAnimation->LoopMode == AnimationLoopMode::Loop && _renderer.LoopMode != AnimationLoopMode::FixedSingle) {
					_renderer.LoopMode = (animation.IsTransition ? AnimationLoopMode::Once : AnimationLoopMode::Loop);
				}
			}

			// The run-in-place is sped up here, see OnUpdate()
			bool isRevUp = ((animation.State & AnimState::RevUp) == AnimState::RevUp);
			float duration = (animation.DurationMs != 0 ? animation.DurationMs * 0.001f : _currentAnimation->AnimDuration);
			if (duration > 0.0f && duration != _renderer.AnimDuration && !isRevUp) {
				// It stays as far through the animation as it was
				if (_renderer.AnimDuration > 0.0f) {
					_renderer.AnimTime *= duration / _renderer.AnimDuration;
				}
				_renderer.AnimDuration = duration;
			}

			std::int32_t frame = (std::int32_t)std::min<std::uint32_t>(animation.Frame, INT32_MAX);
			if (isPaused && _renderer.LoopMode != AnimationLoopMode::FixedSingle) {
				SetAnimationFrame(frame);
			} else if (isPaused || isStarted) {
				ContinueAnimationFrom(frame);
			}
		}

		_renderer.SetRotation(animation.Rotation);
		_renderer.SetScale(animation.ScaleX, animation.ScaleY);
		_renderer.Initialize(animation.RendererType);
		if (animation.RendererType != ActorRendererType::Outline && animation.RendererType != ActorRendererType::FrozenMask) {
			// These two use it for their own transition
			_renderer.SetAlphaF(animation.Alpha);
		}

		ApplyBlendingPreset();
	}

	void RemoteActor::SyncMiscWithServer(std::uint8_t flags)
	{
		bool isDrawn = ((flags & 0x04) != 0);
		if (isDrawn && _isShownAhead && _shotPositions < 2 && !_renderer.IsDrawEnabled()) {
			// Only once it's known how fast it is, its next position comes in a moment
		} else if (isDrawn && _isRevealedLater && !_renderer.IsDrawEnabled()) {
			if (_revealTime == 0) {
				_revealTime = StateInterpolationBuffer::Now() + StateInterpolationBuffer::ServerDelay;
			}
		} else {
			_revealTime = 0;
			_renderer.SetDrawEnabled(isDrawn);
		}
		_renderer.AnimPaused = (flags & 0x08) != 0;
		SetFacingLeft((flags & 0x10) != 0);
		bool flippedY = (flags & 0x20) != 0;
		if (_renderer.IsFlippedY() != flippedY) {
			_renderer.SetFlippedY(flippedY);
			// The anchor follows the flip, as of SetFacingLeft()
			if (_currentTransition != nullptr || _currentAnimation != nullptr) {
				_renderer.UpdateAnchor();
			}
		}

		bool justWarped = (flags & 0x40) != 0;
		if (justWarped) {
			// Collapse the buffer to the most recent position, so the actor teleports instead of interpolating
			_stateBuffer.Reset(_stateBuffer.GetLatest(), StateInterpolationBuffer::Now());
		}
	}

	void RemoteActor::SyncLightsWithServer(ArrayView<const LightEmitter> lights, bool hasSwarm)
	{
		_lights.assign(lights.begin(), lights.end());

		// The one the level gives an object is told when it's made and stays
		if (!GetState(ActorState::Illuminated)) {
			if (!hasSwarm) {
				_illuminateLights.Clear();
			} else if (_illuminateLights.IsEmpty()) {
				_illuminateLights.Create(_levelHandler->GetElapsedFrames());
			}
		}
	}

	void RemoteActor::SetShield(ShieldType shieldType, float timeLeft)
	{
		_activeShield = shieldType;
		_activeShieldTime = (shieldType != ShieldType::None ? timeLeft : 0.0f);
	}

	PlayerType RemoteActor::GetPlayerType() const
	{
		return (_metadata != nullptr ? GetPlayerTypeFromMetadataPath(_metadata->Path) : PlayerType::Jazz);
	}

	void RemoteActor::SetHiddenByScript(bool isHidden, bool isNameHidden)
	{
		_isHiddenByScript = isHidden;
		_isNameHiddenByScript = isNameHidden;
	}

	void RemoteActor::SetSugarRush(float timeLeft)
	{
		_sugarRushLeft = std::max(timeLeft, 0.0f);
	}

	void RemoteActor::SetModifierDecor(std::shared_ptr<ActorBase> decor)
	{
		if (_modifierDecor == decor) {
			return;
		}

		// A remote decoration interpolates its own position unless it's attached, which would fight the gluing below
		if (auto* prevDecor = runtime_cast<RemoteActor>(_modifierDecor.get())) {
			prevDecor->OnDetach(this);
		}

		_modifierDecor = Death::move(decor);

		if (auto* newDecor = runtime_cast<RemoteActor>(_modifierDecor.get())) {
			newDecor->OnAttach(this);
		}
		if (_modifierDecor != nullptr) {
			_modifierDecor->MoveInstantly(_pos, MoveType::Absolute | MoveType::Force);
			_modifierDecor->UpdateRendererPosition();
		}
	}
}

#endif