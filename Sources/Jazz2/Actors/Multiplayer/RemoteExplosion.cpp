#include "RemoteExplosion.h"

#if defined(WITH_MULTIPLAYER)

#include "../Explosion.h"
#include "../../ILevelHandler.h"

namespace Jazz2::Actors::Multiplayer
{
	RemoteExplosion::RemoteExplosion()
		: _isEffectDrawn(false)
	{
	}

	void RemoteExplosion::AssignMetadata(std::uint8_t flags, ActorState state, StringView path, AnimState anim, float rotation, float scaleX, float scaleY, ActorRendererType rendererType, DrawableNode::BlendingPreset blendingPreset)
	{
		RemoteActor::AssignMetadata(flags, state, path, anim, rotation, scaleX, scaleY, rendererType, blendingPreset);

		// It's gone after the last frame, it would start again here if the server says so a bit later. Only ice goes on.
		bool isIce = (anim >= (AnimState)Explosion::Type::IceShrapnel && (std::uint32_t)anim < (std::uint32_t)Explosion::Type::IceShrapnel + 4);
		if (!isIce && _renderer.LoopMode == AnimationLoopMode::Loop) {
			_renderer.LoopMode = AnimationLoopMode::Once;
		}

		// The scale comes from the network, it could be anything
		const float scale = (scaleX > 0.0f && scaleX < 8.0f ? scaleX : 1.0f);
		_isEffectDrawn = Explosion::CreateEffect(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer()), (Explosion::Type)anim, scale);
	}

	bool RemoteExplosion::OnDraw(RenderQueue& renderQueue)
	{
		if (_isEffectDrawn && _levelHandler->GetEffects() != nullptr) {
			return true;
		}
		return RemoteActor::OnDraw(renderQueue);
	}
}

#endif
