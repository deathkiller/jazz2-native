#include "GenericContainer.h"
#include "../Collectibles/CollectibleBase.h"
#include "../Player.h"
#include "../Weapons/TNT.h"
#include "../../ILevelHandler.h"
#include "../../Events/EventSpawner.h"
#include "../../../nCine/Base/Random.h"

namespace Jazz2::Actors::Solid
{
	GenericContainer::GenericContainer()
	{
	}

	bool GenericContainer::CanCauseDamage(ActorBase* collider)
	{
		return _levelHandler->IsReforged() || runtime_cast<Weapons::TNT>(collider);
	}

	bool GenericContainer::OnPerish(ActorBase* collider)
	{
		SpawnContent();

		return SolidObjectBase::OnPerish(collider);
	}

	void GenericContainer::OnUpdate(float timeMult)
	{
		if (_breakOnLanding) {
			_breakOnLanding = false;
			DecreaseHealth(INT32_MAX);
			return;
		}

		_lastSpeedY = _speed.Y;
		SolidObjectBase::OnUpdate(timeMult);
	}

	void GenericContainer::OnHitFloor(float timeMult)
	{
		// The first landing is the container settling where the level has put it
		// The speed of a fall of that height at the gravity of this level, the original's gravity is lighter
		float breakSpeed = std::sqrt(2.0f * _levelHandler->GetGravity() * BreakFallHeight);
		if (_hasLanded && _lastSpeedY > breakSpeed && _health > 0) {
			_breakOnLanding = true;
		}
		_hasLanded = true;

		SolidObjectBase::OnHitFloor(timeMult);
	}

	void GenericContainer::AddContent(EventType eventType, std::int32_t count, const std::uint8_t* eventParams, std::int32_t eventParamsSize)
	{
		if (count > 0) {
			_content.emplace_back(eventType, count, eventParams, eventParamsSize);
		}
	}

	void GenericContainer::AddRandomGems()
	{
		std::int32_t count = 4 + (std::int32_t)Random().Next(0, 4);
		for (std::int32_t i = 0; i < count; i++) {
			std::uint8_t eventParams[2] = { (std::uint8_t)Random().Next(0, 4), 0 };
			AddContent(EventType::Gem, 1, eventParams, sizeof(eventParams));
		}
	}

	void GenericContainer::SpawnContent()
	{
		for (auto& item : _content) {
			// Gems and ammo fly out at random, anything else drops where the container was, as measured in the original
			bool thrown = (item.Type == EventType::Gem || item.Type == EventType::Ammo);
			for (std::int32_t j = 0; j < item.Count; j++) {
				float x = _pos.X + Random().NextFloat(-2.0f, 2.0f);
				float y = _pos.Y - Random().NextFloat(0.0f, 4.0f);
				std::shared_ptr<ActorBase> actor = _levelHandler->EventSpawner()->SpawnEvent(item.Type, item.EventParams,
					ActorState::None, Vector3i((std::int32_t)x, (std::int32_t)y, _renderer.GetLayer() - 10));
				if (actor != nullptr) {
					if (thrown) {
						if (auto* collectible = runtime_cast<Collectibles::CollectibleBase>(actor.get())) {
							// Up to 4 px per tick sideways and 2 px per tick up or down
							Vector2f speed(Random().NextFloat(-4.0f, 4.0f), Random().NextFloat(-2.0f, 2.0f));
							collectible->Throw(speed * Player::LegacyFrameRateScale);
						}
					}
					_levelHandler->AddActor(actor);
				}
			}
		}

		_content.clear();
	}

	GenericContainer::ContainerContent::ContainerContent(EventType eventType, std::int32_t count, const std::uint8_t* eventParams, std::int32_t eventParamsSize)
	{
		Type = eventType;
		Count = count;

		std::memcpy(EventParams, eventParams, eventParamsSize);
		if (eventParamsSize < 16) {
			std::memset(EventParams + eventParamsSize, 0, 16 - eventParamsSize);
		}
	}
}