#include "ShieldLightningShot.h"
#include "../../ILevelHandler.h"
#include "../../Effects/EffectSystem.h"
#include "../../Events/EventMap.h"
#include "../Player.h"
#include "../Explosion.h"

#include "../../../nCine/Base/FrameTimer.h"
#include "../../../nCine/Base/Random.h"
#include "../../../nCine/CommonConstants.h"

using namespace Jazz2::Tiles;

namespace Jazz2::Actors::Weapons
{
	ShieldLightningShot::ShieldLightningShot()
	{
	}

	ShieldLightningShot::~ShieldLightningShot()
	{
#if defined(WITH_AUDIO)
		if (_noise != nullptr) {
			_noise->Stop();
			_noise = nullptr;
		}
#endif
	}

	Task<bool> ShieldLightningShot::OnActivatedAsync(const ActorActivationDetails& details)
	{
		async_await ShotBase::OnActivatedAsync(details);

		SetState(ActorState::SkipPerPixelCollisions, true);
		SetState(ActorState::ApplyGravitation, false);

		async_await RequestMetadataAsync("Weapon/ShieldLightning"_s);

		_timeLeft = 46.0f * TicksToFrames;
		_strength = 3;

		SetAnimation(AnimState::Idle);

		_renderer.SetBlendingPreset(DrawableNode::BlendingPreset::Additive);

		async_return true;
	}

	EventType ShieldLightningShot::GetPersistentType() const
	{
		return EventType::WeaponShieldLightning;
	}

	void ShieldLightningShot::OnPersistState(ActorStateArchive& ar)
	{
		ShotBase::OnPersistState(ar);

#if defined(WITH_AUDIO)
		if (ar.IsLoading()) {
			// The crackling isn't stored, it starts again
			_noise = PlaySfx("Fire"_s, 0.5f, 6.0f);
		}
#endif
	}

	void ShieldLightningShot::OnFire(const std::shared_ptr<ActorBase>& owner, Vector2f gunspotPos, Vector2f speed, float angle, bool isFacingLeft)
	{
		_owner = owner;
		SetFacingLeft(isFacingLeft);

		_gunspotPos = gunspotPos;

		float angleRel = angle * (isFacingLeft ? -1 : 1);

		constexpr float baseSpeed = 2.0f * TickSpeedScale;
		float sinAngle, cosAngle;
		sincosApprox(angleRel, sinAngle, cosAngle);
		_speed.X = (isFacingLeft ? -cosAngle : cosAngle) * baseSpeed;
		_speed.Y = sinAngle * baseSpeed;
		SetAcceleration(_speed.Normalized(), 0.125f * TickAccelScale, 10.0f * TickSpeedScale);
		SetCarriedSpeed(speed.X, true);

		_renderer.SetRotation(angle);
		_renderer.SetDrawEnabled(false);

#if defined(WITH_AUDIO)
		_noise = PlaySfx("Fire"_s, 0.5f, 6.0f);
#endif
	}

	void ShieldLightningShot::OnUpdate(float timeMult)
	{
		std::int32_t n = GetMovementSubstepCount(timeMult);
		TileCollisionParams params = { TileDestructType::Weapon, false, WeaponType::Blaster, _strength };
		for (std::int32_t i = 0; i < n && params.WeaponStrength > 0; i++) {
			TryMovement(timeMult / n, params);
		}
		if (params.TilesDestroyed > 0) {
			if (auto* player = runtime_cast<Player>(_owner.get())) {
				player->AddScore(params.TilesDestroyed * 50);
			}
		}
		if (params.WeaponStrength <= 0) {
			DecreaseHealth(INT32_MAX);
			return;
		}

		ShotBase::OnUpdate(timeMult);

		if (_fired < 255) {
			_fired++;
		}
		if (_fired >= 2) {
			RevealPastMuzzle(_gunspotPos);
		}

		// A blob of plasma in place of the sprite where the effects are drawn
		if (auto* effects = _levelHandler->GetEffects()) {
			if (_renderer.IsDrawEnabled()) {
				if (!effects->IsAttached(_effect)) {
					_effect = effects->CreatePlasma(_pos, PlasmaRadius, _renderer.GetLayer());
				}
				effects->UpdateAttached(_effect, _pos);
			}
		}

#if defined(WITH_AUDIO)
		if (_noise != nullptr) {
			_noise->SetPosition(Vector3f(_pos.X, _pos.Y, 0.8f));
		}
#endif
	}

	bool ShieldLightningShot::OnDraw(RenderQueue& renderQueue)
	{
		return IsEffectDrawn();
	}

	void ShieldLightningShot::OnUpdateHitbox()
	{
		AABBInner = AABBf(_pos.X - 3, _pos.Y - 2, _pos.X + 3, _pos.Y + 4);
	}

	void ShieldLightningShot::OnEmitLights(SmallVectorImpl<LightEmitter>& lights)
	{
		if (_fired >= 2) {
			auto& light = lights.emplace_back();
			light.Pos = _pos;
			light.Intensity = 0.2f;
			light.Brightness = 0.2f;
			light.RadiusNear = 5.0f;
			light.RadiusFar = 40.0f;
		}
	}

	bool ShieldLightningShot::OnPerish(ActorBase* collider)
	{
		Explosion::Create(_levelHandler, Vector3i((std::int32_t)(_pos.X + _speed.X), (std::int32_t)(_pos.Y + _speed.Y), _renderer.GetLayer() + 2), Explosion::Type::Small);
		ReleaseEffect();

		return ShotBase::OnPerish(collider);
	}

	void ShieldLightningShot::OnHitWall(float timeMult)
	{
		// It isn't a flame as the shot of the fire shield, it ricochets as a blaster shot does, as in the original
		if (auto* events = _levelHandler->EventMap()) {
			std::uint8_t* eventParams;
			if (events->GetEventByPosition(_pos.X + _speed.X, _pos.Y + _speed.Y, &eventParams) == EventType::ModifierRicochet) {
				TriggerRicochet(nullptr);
				return;
			}
		}

		DecreaseHealth(INT32_MAX);
	}

	void ShieldLightningShot::OnRicochet()
	{
		Vector2f posBefore = _pos;
		Vector2f speedBefore = Vector2f(_speed.X + _carriedSpeedX, _speed.Y);

		OnRicochetExact();

		_renderer.SetRotation(atan2Approx(_speed.Y, _speed.X));

		CreateRicochetEffect(posBefore, speedBefore, Effects::EffectLook::Plasma, 0.7f);
	}
}