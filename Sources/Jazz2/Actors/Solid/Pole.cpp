#include "Pole.h"
#include "../../ILevelHandler.h"
#include "../Player.h"
#include "../Weapons/ShotBase.h"
#include "../Weapons/FreezerShot.h"
#include "../Weapons/Thunderbolt.h"
#include "../Weapons/TNT.h"

using namespace Jazz2::Tiles;

namespace Jazz2::Actors::Solid
{
	Pole::Pole()
		: _fall(FallDirection::None), _angleVel(0.0f), _angleVelLast(0.0f), _fallTime(0.0f), _bouncesLeft(BouncesMax)
	{
	}

	Pole::~Pole()
	{
		if (_levelHandler != nullptr) {
			for (auto* player : _levelHandler->GetPlayers()) {
				player->CancelCarryingObject(this);
			}
		}
	}

	void Pole::Preload(const ActorActivationDetails& details)
	{
		std::uint8_t theme = details.Params[0];
		switch (theme) {
			default:
			case 0: PreloadMetadataAsync("Pole/Carrotus"_s); break;
			case 1: PreloadMetadataAsync("Pole/Diamondus"_s); break;
			case 2: PreloadMetadataAsync("Pole/DiamondusTree"_s); break;
			case 3: PreloadMetadataAsync("Pole/Jungle"_s); break;
			case 4: PreloadMetadataAsync("Pole/Psych"_s); break;
		}
	}

	Task<bool> Pole::OnActivatedAsync(const ActorActivationDetails& details)
	{
		EventParamsReader params(details);
		std::uint8_t theme = params.GetUint8(0);
		std::int16_t x = params.GetInt16(1);
		std::int16_t y = params.GetInt16(3);

		_pos.X += x;
		_pos.Y += y;
		_renderer.SetLayer(_renderer.GetLayer() - 20);

		SetState(ActorState::CanBeFrozen | ActorState::ApplyGravitation, false);

		bool isSolid = true;
		switch (theme) {
			default:
			case 0: async_await RequestMetadataAsync("Pole/Carrotus"_s); break;
			case 1: async_await RequestMetadataAsync("Pole/Diamondus"_s); break;
			case 2: async_await RequestMetadataAsync("Pole/DiamondusTree"_s); isSolid = false; break;
			case 3: async_await RequestMetadataAsync("Pole/Jungle"_s); break;
			case 4: async_await RequestMetadataAsync("Pole/Psych"_s); break;
		}

		if (isSolid) {
			SetState(ActorState::IsSolidObject, true);
		}

		SetAnimation(AnimState::Default);

		async_return true;
	}

	void Pole::OnUpdate(float timeMult)
	{
		constexpr float FallMultiplier = 0.0036f;
		constexpr float Bounce = -0.2f;

		ActorBase::OnUpdate(timeMult);

		if (_fall == FallDirection::Fallen) {
			// As in the original, a fallen pole is only a line from its base to its tip, players up to 28 px above it or 4 px
			// under it are put on it, nothing collides with it otherwise. The original's position is 2 px further than ours
			// (see GetPoleConverter()), its length is the current frame's height (a script may replace the frame with
			// a shorter one) and our player stands 1.5 px higher.
			SetState(ActorState::IsSolidObject, false);
			float angle = _renderer.GetRotation();
			const GenericGraphicResource* graphics = _currentAnimation->Base;
			std::int32_t frameHeight = graphics->GetFrameRect(_renderer.CurrentFrame).H;
			if (graphics->FrameRects.empty()) {
				frameHeight -= GenericGraphicResource::FrameBorder * 2;
			}
			Vector2f base = _pos + Vector2f(2.0f, 2.0f);
			Vector2f tip = base + Vector2f(std::sin(angle), -std::cos(angle)) * (float)frameHeight;
			float left = std::min(base.X, tip.X);
			float right = std::max(base.X, tip.X);
			// A pole that ended up about upright has no slope to put anyone on
			bool hasLine = (right - left > 1.0f);
			for (auto* player : _levelHandler->GetPlayers()) {
				Vector2f pos = player->GetPos();
				if (hasLine && pos.X > left && pos.X < right && player->GetSpeed().Y > -Player::LegacyFrameRateScale) {
					float lineY = base.Y + (pos.X - base.X) * (tip.Y - base.Y) / (tip.X - base.X);
					float legacyY = pos.Y + 1.5f;
					if (legacyY > lineY - 28.0f && legacyY < lineY + 4.0f) {
						player->UpdateCarryingObject(this);
						player->MoveInstantly(Vector2f(pos.X, lineY - 27.5f - 1.5f), MoveType::Absolute | MoveType::Force);
						continue;
					}
				}
				player->CancelCarryingObject(this);
			}
			return;
		}

		if (_fall != FallDirection::Left && _fall != FallDirection::Right) {
			return;
		}

		_fallTime += timeMult;

		if (_fall == FallDirection::Right) {
			if (_angleVel > 0 && IsPositionBlocked()) {
				if (_bouncesLeft > 0) {
					if (_bouncesLeft == BouncesMax) {
						_angleVelLast = _angleVel;
						PlaySfx("FallEnd"_s, 0.8f);
					}

					_bouncesLeft--;
					_angleVel = Bounce * _bouncesLeft * _angleVelLast;
				} else {
					_fall = FallDirection::Fallen;
				}
			} else {
				_angleVel += FallMultiplier * timeMult;
				_renderer.SetRotation(_renderer.GetRotation() + _angleVel * timeMult);
				SetState(ActorState::IsDirty, true);
			}
		} else if (_fall == FallDirection::Left) {
			if (_angleVel < 0 && IsPositionBlocked()) {
				if (_bouncesLeft > 0) {
					if (_bouncesLeft == BouncesMax) {
						_angleVelLast = _angleVel;
						PlaySfx("FallEnd"_s, 0.8f);
					}

					_bouncesLeft--;
					_angleVel = Bounce * _bouncesLeft * _angleVelLast;
				} else {
					_fall = FallDirection::Fallen;
				}
			} else {
				_angleVel -= FallMultiplier * timeMult;
				_renderer.SetRotation(_renderer.GetRotation() + _angleVel * timeMult);
				SetState(ActorState::IsDirty, true);
			}
		}
	}

	bool Pole::OnTileDeactivated()
	{
		// As measured in the original, a pole never deactivates, so a fallen one stays fallen
		return false;
	}

	void Pole::OnPersistState(ActorStateArchive& ar)
	{
		ActorBase::OnPersistState(ar);

		ar.Value<std::uint8_t>(_fall);
		ar.ValueAsLE(_angleVel);
		ar.ValueAsLE(_angleVelLast);
		ar.ValueAsLE(_fallTime);
		ar.VariableInt32(_bouncesLeft);
	}

	void Pole::OnPacketReceived(MemoryStream& packet)
	{
		FallDirection fall = (FallDirection)packet.ReadValue<std::uint8_t>();
		if (fall == FallDirection::Left || fall == FallDirection::Right) {
			Fall(fall);
		}
	}

	bool Pole::OnHandleCollision(ActorBase* other)
	{
		if (auto* shotBase = runtime_cast<Weapons::ShotBase>(other)) {
			if (shotBase->GetStrength() > 0) {
				FallDirection fallDirection;
				if (auto* thunderbolt = runtime_cast<Weapons::Thunderbolt>(shotBase)) {
					fallDirection = (_pos.X < shotBase->GetPos().X ? FallDirection::Left : FallDirection::Right);
				} else {
					fallDirection = (shotBase->GetSpeed().X < 0.0f ? FallDirection::Left : FallDirection::Right);
				}
				Fall(fallDirection);
				shotBase->DecreaseHealth(1);
				return true;
			} else if (shotBase->GetFrozenDuration() > 0.0f) {
				shotBase->DecreaseHealth(INT32_MAX);
				return true;
			}
		} else if (auto* tnt = runtime_cast<Weapons::TNT>(other)) {
			Fall(tnt->GetPos().X > _pos.X ? FallDirection::Left : FallDirection::Right);
			return true;
		}

		return false;
	}

	bool Pole::CanCauseDamage(ActorBase* collider)
	{
		return _levelHandler->IsReforged() || runtime_cast<Weapons::TNT>(collider);
	}

	void Pole::Fall(FallDirection dir)
	{
		if (_fall != FallDirection::None) {
			return;
		}

		_fall = dir;
		SetState(ActorState::IsInvulnerable | ActorState::IsSolidObject, true);
		PlaySfx("FallStart"_s, 0.6f);

		SendPacket(arrayView({ (std::uint8_t)_fall }));
	}

	bool Pole::IsPositionBlocked()
	{
		constexpr float Ratio1 = 0.96f;
		constexpr float Ratio2 = 0.8f;
		constexpr float Ratio3 = 0.6f;
		constexpr float Ratio4 = 0.3f;

		float angle = _renderer.GetRotation() - fPiOver2;
		float rx, ry;
		sincosApprox(angle, ry, rx);
		float radius = (float)_currentAnimation->Base->FrameDimensions.Y;
		TileCollisionParams params = { TileDestructType::None, true };

		if (_fallTime > 20) {
			// Check radius 1
			{
				float x = _pos.X + (rx * Ratio1 * radius);
				float y = _pos.Y + (ry * Ratio1 * radius);
				AABBf aabb = AABBf(x - 3, y - 3, x + 7, y + 7);
				if (!_levelHandler->IsPositionEmpty(this, aabb, params)) {
					return true;
				}
			}
			// Check radius 2
			{
				float x = _pos.X + (rx * Ratio2 * radius);
				float y = _pos.Y + (ry * Ratio2 * radius);
				AABBf aabb = AABBf(x - 3, y - 3, x + 7, y + 7);
				if (!_levelHandler->IsPositionEmpty(this, aabb, params)) {
					return true;
				}
			}
		}
		// Check radius 3
		{
			float x = _pos.X + (rx * Ratio3 * radius);
			float y = _pos.Y + (ry * Ratio3 * radius);
			AABBf aabb = AABBf(x - 3, y - 3, x + 7, y + 7);
			if (!_levelHandler->IsPositionEmpty(this, aabb, params)) {
				return true;
			}
		}
		// Check radius 4
		{
			float x = _pos.X + (rx * Ratio4 * radius);
			float y = _pos.Y + (ry * Ratio4 * radius);
			AABBf aabb = AABBf(x - 3, y - 3, x + 7, y + 7);
			if (!_levelHandler->IsPositionEmpty(this, aabb, params)) {
				return true;
			}
		}

		return false;
	}
}