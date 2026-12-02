#include "ActorStateArchive.h"
#include "ActorBase.h"
#include "Player.h"
#include "../ILevelHandler.h"

#include <IO/MemoryStream.h>

using namespace Death::Containers;
using namespace Death::IO;

namespace Jazz2::Actors
{
	ActorStateContext::ActorStateContext(ILevelHandler* levelHandler)
		: _levelHandler(levelHandler)
	{
	}

	std::int32_t ActorStateContext::IndexOf(const ActorBase* actor) const
	{
		auto it = _storedIndices.find(actor);
		return (it != _storedIndices.end() ? it->second : -1);
	}

	void ActorStateContext::AddStored(ArrayView<ActorBase* const> actors)
	{
		_storedIndices.reserve(_storedIndices.size() + actors.size());
		for (ActorBase* actor : actors) {
			_storedIndices.emplace(actor, std::int32_t(_storedIndices.size()));
		}
	}

	ArrayView<const std::shared_ptr<ActorBase>> ActorStateContext::GetRestored() const
	{
		return _restored;
	}

	void ActorStateContext::ReserveRestored(std::size_t count)
	{
		_restored.reserve(count);
	}

	void ActorStateContext::AddRestored(std::shared_ptr<ActorBase> actor)
	{
		_restored.push_back(Death::move(actor));
	}

	void ActorStateContext::DropRestored(std::size_t index)
	{
		if (index < _restored.size()) {
			_restored[index] = nullptr;
		}
	}

	ActorStateArchive::ActorStateArchive(Stream& stream, bool loading, ActorStateContext& context)
		: StateArchive(stream, loading), _context(context)
	{
	}

	bool ActorStateArchive::Framed(Function<void(ActorStateArchive&)>&& persist)
	{
		if (IsSaving()) {
			MemoryStream frame(64);
			ActorStateArchive nested(frame, false, _context);
			persist(nested);
			std::uint32_t size = std::uint32_t(frame.GetSize());
			VariableUint32(size);
			Bytes(frame.GetBuffer(), size);
			return true;
		}

		std::uint32_t size = 0;
		Count(size);
		SmallVector<std::uint8_t, 256> buffer;
		buffer.resize_for_overwrite(size);
		Bytes(buffer.data(), size);
		if (HasError()) {
			return false;
		}
		MemoryStream frame(buffer.data(), std::int64_t(size));
		ActorStateArchive nested(frame, true, _context);
		persist(nested);
		return (!nested.HasError() && frame.GetPosition() == std::int64_t(size));
	}

	std::shared_ptr<ActorBase> ActorStateArchive::ReadReference()
	{
		std::uint8_t kind = 0;
		Value(kind);
		switch (kind) {
			case 0:
				return nullptr;
			case 1: {
				std::uint8_t playerIndex = 0;
				Value(playerIndex);
				for (Player* player : _context._levelHandler->GetPlayers()) {
					if (player->GetPlayerIndex() == playerIndex) {
						return player->shared_from_this();
					}
				}
				return nullptr;
			}
			case 2: {
				std::uint32_t index = 0;
				VariableUint32(index);
				ArrayView<const std::shared_ptr<ActorBase>> restored = _context.GetRestored();
				return (index < restored.size() ? restored[index] : nullptr);
			}
			default:
				SetError();
				return nullptr;
		}
	}

	void ActorStateArchive::WriteReference(const ActorBase* actor)
	{
		std::uint8_t kind = 0;
		if (actor != nullptr) {
			if (const auto* player = runtime_cast<Player>(actor)) {
				kind = 1;
				Value(kind);
				std::uint8_t playerIndex = player->GetPlayerIndex();
				Value(playerIndex);
				return;
			}
			std::int32_t index = _context.IndexOf(actor);
			if (index >= 0) {
				kind = 2;
				Value(kind);
				VariableUint32(index);
				return;
			}
		}
		// Not stored, it's gone in the restored level
		Value(kind);
	}
}
