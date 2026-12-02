#pragma once

#include "../StateArchive.h"
#include "../../nCine/Base/HashMap.h"

#include <memory>

#include <Base/TypeInfo.h>
#include <Containers/ArrayView.h>
#include <Containers/Function.h>
#include <Containers/SmallVector.h>

namespace Jazz2
{
	class ILevelHandler;
}

namespace Jazz2::Actors
{
	class ActorBase;
	class ActorStateArchive;

	/**
		@brief Objects of one pass that writes or restores a level state snapshot

		Lives only while the snapshot is written or read. A player is referred to by its index, another object by its
		index among the stored objects, see @ref ActorStateArchive::Ref().
	*/
	class ActorStateContext
	{
		friend class ActorStateArchive;

	public:
		/** @brief Creates a new instance, references to players are resolved by the players of @p levelHandler */
		explicit ActorStateContext(ILevelHandler* levelHandler);

		ActorStateContext(const ActorStateContext&) = delete;
		ActorStateContext& operator=(const ActorStateContext&) = delete;

		/** @brief Returns the index of a stored object, `-1` if it isn't stored */
		std::int32_t IndexOf(const ActorBase* actor) const;
		/** @brief Adds objects that are stored, they get the next indices in the same order */
		void AddStored(Death::Containers::ArrayView<ActorBase* const> actors);

		/** @brief Returns the restored objects by their indices, `nullptr` for those that weren't restored */
		Death::Containers::ArrayView<const std::shared_ptr<ActorBase>> GetRestored() const;
		/** @brief Reserves room for a number of restored objects */
		void ReserveRestored(std::size_t count);
		/** @brief Adds a restored object, `nullptr` keeps the index of one that couldn't be made again */
		void AddRestored(std::shared_ptr<ActorBase> actor);
		/** @brief Removes a restored object whose state couldn't be read, its index stays */
		void DropRestored(std::size_t index);

	private:
		ILevelHandler* _levelHandler;
		nCine::HashMap<const ActorBase*, std::int32_t> _storedIndices;
		Death::Containers::SmallVector<std::shared_ptr<ActorBase>, 0> _restored;
	};

	/**
		@brief State archive of an object in a level state snapshot

		Adds references to the other objects of the same snapshot, see @ref ActorBase::OnPersistState().
	*/
	class ActorStateArchive : public StateArchive
	{
	public:
		ActorStateArchive(Death::IO::Stream& stream, bool loading, ActorStateContext& context);

		/**
		 * @brief Reads or writes a nested state with its size in front
		 *
		 * A nested state that reads less or more than it wrote can't shift what follows. Returns `false` if the nested
		 * state wasn't read whole when loading.
		 */
		bool Framed(Death::Containers::Function<void(ActorStateArchive&)>&& persist);

		/** @brief Reads or writes a reference to another object, `nullptr` if it isn't in the snapshot or isn't a @p T */
		template<typename T>
		void Ref(std::shared_ptr<T>& actor)
		{
			if (IsLoading()) {
				actor = runtime_cast<T>(ReadReference());
			} else {
				WriteReference(actor.get());
			}
		}

		/** @overload */
		template<typename T>
		void Ref(std::weak_ptr<T>& actor)
		{
			if (IsLoading()) {
				actor = runtime_cast<T>(ReadReference());
			} else {
				WriteReference(actor.lock().get());
			}
		}

		/** @overload */
		template<typename T>
		void Ref(T*& actor)
		{
			if (IsLoading()) {
				actor = runtime_cast<T>(ReadReference().get());
			} else {
				WriteReference(actor);
			}
		}

	private:
		ActorStateContext& _context;

		std::shared_ptr<ActorBase> ReadReference();
		void WriteReference(const ActorBase* actor);
	};
}
