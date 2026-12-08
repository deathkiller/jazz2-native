#include "RemoteTracedShot.h"

#if defined(WITH_MULTIPLAYER)

#include "../../ILevelHandler.h"
#include "../../Effects/EffectSystem.h"
#include "../Weapons/ShieldLightningShot.h"

namespace Jazz2::Actors::Multiplayer
{
	RemoteTracedShot::RemoteTracedShot(Kind kind)
		: _effect{}, _timedAnimation(nullptr), _kind(kind)
	{
	}

	void RemoteTracedShot::OnUpdate(float timeMult)
	{
		// A toaster flame shows a frame every 8 ticks and stops on the last one, the same as on the owner's side
		if (_kind == Kind::Flame && _currentAnimation != nullptr && _currentAnimation != _timedAnimation) {
			_timedAnimation = _currentAnimation;
			if (_currentAnimation->FrameCount > 0) {
				_renderer.AnimDuration = float(_currentAnimation->FrameCount) * 8.0f / 70.0f;
				_renderer.LoopMode = AnimationLoopMode::Once;
			}
		}

		RemoteActor::OnUpdate(timeMult);

		// A shot is hidden while it's still in the gun, the effect starts once it's out, the same as on the owner's side
		auto* effects = _levelHandler->GetEffects();
		if (effects == nullptr || !_renderer.IsDrawEnabled() || _currentAnimation == nullptr) {
			return;
		}

		if (!effects->IsAttached(_effect)) {
			bool upgraded = (((std::uint32_t)_currentAnimation->State & 0x01) != 0);
			if (_kind == Kind::Tracer) {
				_effect = effects->CreateTracer(_pos, upgraded ? Effects::EffectLook::FireUpgraded : Effects::EffectLook::Fire,
					upgraded ? 12.0f : 10.0f, upgraded ? 0.6f : 0.5f, _renderer.GetLayer());
			} else if (_kind == Kind::Plasma) {
				_effect = effects->CreatePlasma(_pos, Weapons::ShieldLightningShot::PlasmaRadius, _renderer.GetLayer());
			} else if (_kind == Kind::Flame) {
				_effect = effects->CreateFlame(_pos, upgraded ? Effects::EffectLook::Volt : Effects::EffectLook::FireUpgraded, _renderer.GetLayer());
			} else {
				_effect = effects->CreateTrail(_pos, Effects::EffectLook::Fire, upgraded ? 1.1f : 0.9f, _renderer.GetLayer());
			}
		}
		effects->UpdateAttached(_effect, _pos);
		if (_kind == Kind::Flame) {
			float progress = (_renderer.AnimDuration > 0.0f ? _renderer.AnimTime / _renderer.AnimDuration : 0.0f);
			effects->SetAttachedIntensity(_effect, (0.65f - progress) / 0.25f);
		}
	}

	bool RemoteTracedShot::OnDraw(RenderQueue& renderQueue)
	{
		if (_kind == Kind::Tracer || _kind == Kind::Plasma) {
			auto* effects = _levelHandler->GetEffects();
			if (effects != nullptr && effects->IsAttached(_effect)) {
				return true;
			}
		}
		return RemoteActor::OnDraw(renderQueue);
	}
}

#endif
