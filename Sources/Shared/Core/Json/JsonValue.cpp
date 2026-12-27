#include "JsonValue.h"
#include "JsonDocument.h"
#include "JsonWriter.h"
#include "Implementation/JsonBuffer.h"
#include "Implementation/JsonNumbers.h"
#include "../../Asserts.h"

#include <chrono>
#include <cstdlib>
#include <new>

// Standard libraries of game consoles mostly don't have it
#if (defined(DEATH_TARGET_WINDOWS) || defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_EMSCRIPTEN) || defined(__linux__)) && \
	!defined(DEATH_TARGET_XBOX) && !defined(DEATH_TARGET_CONSTRAINED_MEMORY)
#	define __DEATH_JSON_RANDOM_DEVICE
#	include <random>
#endif

namespace Death { namespace Json {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	using namespace Containers;
	using namespace Implementation;

	namespace
	{
		constexpr std::uint32_t NotFound = UINT32_MAX;

		const JsonValue NullValue;

		DEATH_ALWAYS_INLINE std::uint64_t RotateLeft(std::uint64_t value, std::int32_t count)
		{
			return (value << count) | (value >> (64 - count));
		}

		struct SipState {
			std::uint64_t V0, V1, V2, V3;

			DEATH_ALWAYS_INLINE void Mix()
			{
				V0 += V1; V1 = RotateLeft(V1, 13); V1 ^= V0; V0 = RotateLeft(V0, 32);
				V2 += V3; V3 = RotateLeft(V3, 16); V3 ^= V2;
				V0 += V3; V3 = RotateLeft(V3, 21); V3 ^= V0;
				V2 += V1; V1 = RotateLeft(V1, 17); V1 ^= V2; V2 = RotateLeft(V2, 32);
			}
		};

		std::uint64_t GetSipHash(const char* data, std::size_t size, std::uint64_t key0, std::uint64_t key1)
		{
			SipState state = { key0 ^ 0x736F6D6570736575u, key1 ^ 0x646F72616E646F6Du, key0 ^ 0x6C7967656E657261u, key1 ^ 0x7465646279746573u };
			std::uint64_t last = std::uint64_t(size) << 56;
			for (; size >= 8; size -= 8, data += 8) {
				std::uint64_t part;
				std::memcpy(&part, data, 8);
				state.V3 ^= part;
				state.Mix();
				state.V0 ^= part;
			}
			for (std::size_t i = 0; i < size; i++) {
				last |= std::uint64_t(std::uint8_t(data[i])) << (i * 8);
			}
			state.V3 ^= last;
			state.Mix();
			state.V0 ^= last;
			state.V2 ^= 0xFF;
			state.Mix();
			state.Mix();
			state.Mix();
			return state.V0 ^ state.V1 ^ state.V2 ^ state.V3;
		}

		struct HashKey {
			std::uint64_t Key0, Key1;

			HashKey()
				: Key0(0x9E3779B97F4A7C15u), Key1(0xD1B54A32D192ED03u)
			{
				// Time and addresses are used everywhere, there's nothing better on some platforms
				static const char Anchor = 0;
				std::uint64_t parts[6] = {
					std::uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()),
					std::uint64_t(std::chrono::system_clock::now().time_since_epoch().count()),
					std::uint64_t(reinterpret_cast<std::uintptr_t>(&Anchor)), std::uint64_t(reinterpret_cast<std::uintptr_t>(this)), 0, 0
				};
#if defined(__DEATH_JSON_RANDOM_DEVICE)
				std::random_device random;
				parts[4] = (std::uint64_t(random()) << 32) | random();
				parts[5] = (std::uint64_t(random()) << 32) | random();
#endif
				std::uint64_t first = GetSipHash(reinterpret_cast<const char*>(parts), sizeof(parts), Key0, Key1);
				Key1 = GetSipHash(reinterpret_cast<const char*>(parts), sizeof(parts), Key1, first);
				Key0 = first;
			}
		};

		// Names can come from anybody, so it has to be impossible to choose them in a way that all have the same hash.
		// That's why it's a keyed hash, and the key is different each time the application is started.
		std::uint32_t GetHash(StringView name)
		{
			static const HashKey Key;
			return std::uint32_t(GetSipHash(name.data(), name.size(), Key.Key0, Key.Key1));
		}
		void* Allocate(std::size_t size)
		{
			void* memory = std::malloc(size);
			if DEATH_UNLIKELY(memory == nullptr) {
				// The same what happens in all containers, nothing reasonable can be done with a value that is only half built
				std::abort();
			}
			return memory;
		}
	}

	static_assert(sizeof(JsonValue) == 16, "Unexpected size of JsonValue");

	JsonValue::JsonValue(bool value) noexcept
		: JsonValue()
	{
		_kind = (value ? Kind::True : Kind::False);
	}

	JsonValue::JsonValue(double value) noexcept
		: JsonValue()
	{
		_kind = Kind::Double;
		Store(PayloadOffset, value);
	}

	JsonValue::JsonValue(float value) noexcept
		: JsonValue()
	{
		_kind = Kind::Float;
		Store(PayloadOffset, value);
	}

	JsonValue::JsonValue(StringView value)
		: JsonValue()
	{
		std::size_t size = value.size();
		DEATH_ASSERT(size < UINT32_MAX, "Too long string", );
		if (size <= MaxShortLength) {
			_kind = Kind::ShortString;
			_shortLength = std::uint8_t(size);
			CopyShort(_data, value.data(), size);
			return;
		}

		Store(LengthOffset, std::uint32_t(size));
		constexpr StringViewFlags LiteralFlags = StringViewFlags::Global | StringViewFlags::NullTerminated;
		if ((value.flags() & LiteralFlags) == LiteralFlags) {
			_kind = Kind::GlobalString;
			Store(PayloadOffset, value.data());
			return;
		}
		char* data = static_cast<char*>(Allocate(size + 1));
		std::memcpy(data, value.data(), size);
		data[size] = '\0';
		_kind = Kind::LongString;
		Store(PayloadOffset, static_cast<const char*>(data));
	}

	JsonValue::JsonValue(const JsonElement& element)
		: JsonValue()
	{
		switch (element.GetType()) {
			case JsonType::Null:
				break;
			case JsonType::Bool:
				_kind = (element.AsBool() ? Kind::True : Kind::False);
				break;
			case JsonType::Number: {
				if (element.IsInteger()) {
					std::int64_t value;
					if (element.TryGet(value)) {
						SetInteger(value);
					} else {
						SetUnsigned(element.AsUInt64());
					}
				} else {
					// Infinity is kept for a number that is out of range, so it isn't mistaken for zero
					double value;
					if (!element.TryGet(value)) {
						bool isNegative = element.GetText(element.GetItem()).hasPrefix('-');
						std::uint64_t bits = (isNegative ? 0xFFF0000000000000u : 0x7FF0000000000000u);
						std::memcpy(&value, &bits, sizeof(value));
					}
					_kind = Kind::Double;
					Store(PayloadOffset, value);
				}
				break;
			}
			case JsonType::String:
				new(this) JsonValue(element.AsString());
				break;
			case JsonType::Array: {
				MakeType(Kind::Array);
				std::uint32_t size = std::uint32_t(element.Size());
				if (size != 0) {
					Grow(size);
					JsonValue* items = GetItems();
					for (const JsonElement& item : element.GetElements()) {
						new(items++) JsonValue(item);
						GetBlock()->Size++;
					}
				}
				break;
			}
			case JsonType::Object: {
				MakeType(Kind::Object);
				std::uint32_t size = std::uint32_t(element.Size());
				if (size != 0) {
					Grow(size);
					Member* members = GetMemberData();
					for (JsonMember member : element.GetMembers()) {
						new(&members->Name) JsonValue(member.Name);
						new(&members->Value) JsonValue(member.Value);
						members++;
						GetBlock()->Size++;
					}
					RebuildIndex();
				}
				break;
			}
		}
	}

	JsonValue::JsonValue(const JsonValue& other)
		: _kind(other._kind), _shortLength(other._shortLength)
	{
		std::memcpy(_data, other._data, sizeof(_data));
		if (_kind < Kind::LongString) {
			return;
		}
		if (_kind == Kind::LongString) {
			std::uint32_t size = Load<std::uint32_t>(LengthOffset);
			char* data = static_cast<char*>(Allocate(std::size_t(size) + 1));
			std::memcpy(data, other.Load<const char*>(PayloadOffset), std::size_t(size) + 1);
			Store(PayloadOffset, static_cast<const char*>(data));
			return;
		}

		Store(PayloadOffset, static_cast<Block*>(nullptr));
		Block* block = other.GetBlock();
		if (block == nullptr || block->Size == 0) {
			return;
		}
		Grow(block->Size);
		if (_kind == Kind::Array) {
			const JsonValue* source = other.GetItems();
			JsonValue* items = GetItems();
			for (std::uint32_t i = 0; i < block->Size; i++) {
				new(&items[i]) JsonValue(source[i]);
			}
			GetBlock()->Size = block->Size;
		} else {
			const Member* source = other.GetMemberData();
			Member* members = GetMemberData();
			for (std::uint32_t i = 0; i < block->Size; i++) {
				new(&members[i].Name) JsonValue(source[i].Name);
				new(&members[i].Value) JsonValue(source[i].Value);
			}
			GetBlock()->Size = block->Size;
			RebuildIndex();
		}
	}

	JsonValue& JsonValue::operator=(const JsonValue& other)
	{
		if (this != &other) {
			// The other value can be a part of this one, so it has to be copied first
			JsonValue copy(other);
			*this = Death::move(copy);
		}
		return *this;
	}

	JsonValue& JsonValue::operator=(JsonValue&& other) noexcept
	{
		if (this != &other) {
			JsonValue previous(Death::move(*this));
			_kind = other._kind;
			_shortLength = other._shortLength;
			std::memcpy(_data, other._data, sizeof(_data));
			other._kind = Kind::Null;
		}
		return *this;
	}

	void JsonValue::Release() noexcept
	{
		if (_kind == Kind::LongString) {
			std::free(const_cast<char*>(Load<const char*>(PayloadOffset)));
		} else {
			Block* block = GetBlock();
			if (block != nullptr) {
				if (_kind == Kind::Array) {
					JsonValue* items = GetItems();
					for (std::uint32_t i = 0; i < block->Size; i++) {
						items[i].~JsonValue();
					}
				} else {
					Member* members = GetMemberData();
					for (std::uint32_t i = 0; i < block->Size; i++) {
						members[i].~Member();
					}
				}
				std::free(block);
			}
		}
		_kind = Kind::Null;
	}

	JsonValue JsonValue::MakeArray(std::size_t capacity)
	{
		JsonValue value;
		value.MakeType(Kind::Array);
		value.Reserve(capacity);
		return value;
	}

	JsonValue JsonValue::MakeObject(std::size_t capacity)
	{
		JsonValue value;
		value.MakeType(Kind::Object);
		value.Reserve(capacity);
		return value;
	}

	bool JsonValue::Parse(StringView text, JsonValue& value, JsonReadFlags flags, JsonError* error)
	{
		JsonDocument document;
		bool success = document.Parse(text, flags);
		value = JsonValue(document.GetRoot());
		if (error != nullptr) {
			*error = document.GetError();
		}
		return success;
	}

	JsonType JsonValue::GetType() const noexcept
	{
		constexpr JsonType Types[] = {
			JsonType::Null, JsonType::Bool, JsonType::Bool, JsonType::Number, JsonType::Number, JsonType::Number, JsonType::Number,
			JsonType::String, JsonType::String, JsonType::String, JsonType::Array, JsonType::Object
		};
		return Types[std::size_t(_kind)];
	}

	std::size_t JsonValue::Size() const noexcept
	{
		if (_kind < Kind::Array) {
			return 0;
		}
		Block* block = GetBlock();
		return (block != nullptr ? block->Size : 0);
	}

	JsonValue* JsonValue::GetItems() const noexcept
	{
		static_assert(sizeof(Block) % alignof(JsonValue) == 0, "Items have to be aligned");
		return reinterpret_cast<JsonValue*>(GetBlock() + 1);
	}

	JsonValue::Member* JsonValue::GetMemberData() const noexcept
	{
		return reinterpret_cast<Member*>(GetBlock() + 1);
	}

	const JsonValue& JsonValue::operator[](std::size_t index) const noexcept
	{
		return (_kind == Kind::Array && index < Size() ? GetItems()[index] : NullValue);
	}

	ArrayView<const JsonValue> JsonValue::GetElements() const noexcept
	{
		if (_kind != Kind::Array || GetBlock() == nullptr) {
			return {};
		}
		return {GetItems(), Size()};
	}

	ArrayView<JsonValue> JsonValue::GetElements() noexcept
	{
		if (_kind != Kind::Array || GetBlock() == nullptr) {
			return {};
		}
		return {GetItems(), Size()};
	}

	JsonValue& JsonValue::Append(JsonValue value)
	{
		MakeType(Kind::Array);
		JsonValue* item = AddItem();
		new(item) JsonValue(Death::move(value));
		return *item;
	}

	JsonValue& JsonValue::Insert(std::size_t index, JsonValue value)
	{
		MakeType(Kind::Array);
		std::size_t size = Size();
		if (index >= size) {
			return Append(Death::move(value));
		}
		AddItem();
		JsonValue* items = GetItems();
		// The value can be moved in memory as it is, there's nothing what would reference it
		std::memmove(static_cast<void*>(items + index + 1), static_cast<const void*>(items + index), (size - index) * sizeof(JsonValue));
		return *new(items + index) JsonValue(Death::move(value));
	}

	bool JsonValue::RemoveAt(std::size_t index)
	{
		std::size_t size = Size();
		if (index >= size) {
			return false;
		}
		Block* block = GetBlock();
		if (_kind == Kind::Array) {
			JsonValue* items = GetItems();
			items[index].~JsonValue();
			std::memmove(static_cast<void*>(items + index), static_cast<const void*>(items + index + 1), (size - index - 1) * sizeof(JsonValue));
			block->Size--;
		} else {
			Member* members = GetMemberData();
			RemoveFromIndex(std::uint32_t(index));
			members[index].~Member();
			std::memmove(static_cast<void*>(members + index), static_cast<const void*>(members + index + 1), (size - index - 1) * sizeof(Member));
			block->Size--;
		}
		return true;
	}

	const JsonValue& JsonValue::operator[](StringView name) const noexcept
	{
		const JsonValue* value = Find(name);
		return (value != nullptr ? *value : NullValue);
	}

	const JsonValue* JsonValue::Find(StringView name) const noexcept
	{
		std::uint32_t index = FindIndex(name);
		return (index != NotFound ? &GetMemberData()[index].Value : nullptr);
	}

	JsonValue* JsonValue::Find(StringView name) noexcept
	{
		std::uint32_t index = FindIndex(name);
		return (index != NotFound ? &GetMemberData()[index].Value : nullptr);
	}

	JsonValueMemberRange<const JsonValue> JsonValue::GetMembers() const noexcept
	{
		if (_kind != Kind::Object || GetBlock() == nullptr) {
			return {nullptr, nullptr};
		}
		const Member* members = GetMemberData();
		return {members, members + Size()};
	}

	JsonValueMemberRange<JsonValue> JsonValue::GetMembers() noexcept
	{
		if (_kind != Kind::Object || GetBlock() == nullptr) {
			return {nullptr, nullptr};
		}
		Member* members = GetMemberData();
		return {members, members + Size()};
	}

	JsonValue& JsonValue::Set(StringView name, JsonValue value)
	{
		JsonValue* existing = Find(name);
		if (existing != nullptr) {
			*existing = Death::move(value);
			return *existing;
		}
		return Add(name, Death::move(value));
	}

	JsonValue& JsonValue::GetOrAdd(StringView name)
	{
		JsonValue* existing = Find(name);
		return (existing != nullptr ? *existing : Add(name, JsonValue{}));
	}

	JsonValue& JsonValue::Add(StringView name, JsonValue value)
	{
		// The name can be a part of this value, so it has to be copied before anything changes
		JsonValue nameValue(name);
		MakeType(Kind::Object);
		Member* member = reinterpret_cast<Member*>(AddItem());
		new(&member->Name) JsonValue(Death::move(nameValue));
		new(&member->Value) JsonValue(Death::move(value));
		Block* block = GetBlock();
		AddToIndex(block, block->Size - 1);
		return member->Value;
	}

	bool JsonValue::Remove(StringView name)
	{
		if (FindIndex(name) == NotFound) {
			return false;
		}

		// The name can be a part of the removed member
		JsonValue nameValue(name);
		name = nameValue.AsString();
		Block* block = GetBlock();
		Member* members = GetMemberData();
		std::uint32_t count = 0, removedIndex = 0;
		for (std::uint32_t i = 0; i < block->Size; i++) {
			if (members[i].Name.AsString() == name) {
				removedIndex = i;
				count++;
			}
		}
		if (count == 1) {
			return RemoveAt(removedIndex);
		}

		// If it's there more times, all of them are removed at once
		std::uint32_t size = 0;
		for (std::uint32_t i = 0; i < block->Size; i++) {
			if (members[i].Name.AsString() == name) {
				members[i].~Member();
			} else {
				if (size != i) {
					std::memcpy(static_cast<void*>(&members[size]), static_cast<const void*>(&members[i]), sizeof(Member));
				}
				size++;
			}
		}
		block->Size = size;
		RebuildIndex();
		return true;
	}

	void JsonValue::Clear() noexcept
	{
		if (_kind >= Kind::Array) {
			Kind kind = _kind;
			Release();
			_kind = kind;
			Store(PayloadOffset, static_cast<Block*>(nullptr));
		} else {
			*this = JsonValue{};
		}
	}

	void JsonValue::Reserve(std::size_t capacity)
	{
		if (_kind < Kind::Array) {
			return;
		}
		Block* block = GetBlock();
		if (capacity > (block != nullptr ? block->Capacity : 0)) {
			DEATH_ASSERT(capacity < UINT32_MAX / 4, "Too many items", );
			Grow(std::uint32_t(capacity));
		}
	}

	void JsonValue::MakeType(Kind kind)
	{
		if (_kind != kind) {
			*this = JsonValue{};
			_kind = kind;
			Store(PayloadOffset, static_cast<Block*>(nullptr));
		}
	}

	std::size_t JsonValue::GetBlockSize(Kind kind, std::uint32_t capacity) noexcept
	{
		std::size_t size = sizeof(Block) + std::size_t(capacity) * (kind == Kind::Object ? sizeof(Member) : sizeof(JsonValue));
		if (kind == Kind::Object && capacity >= MinIndexedCapacity) {
			std::uint32_t tableSize = 64;
			while (tableSize < capacity * 2) {
				tableSize *= 2;
			}
			size += tableSize * sizeof(std::uint32_t);
		}
		return size;
	}

	std::uint32_t* JsonValue::GetIndexTable(Block* block, std::uint32_t& mask) noexcept
	{
		std::uint32_t tableSize = 64;
		while (tableSize < block->Capacity * 2) {
			tableSize *= 2;
		}
		mask = tableSize - 1;
		return reinterpret_cast<std::uint32_t*>(reinterpret_cast<Member*>(block + 1) + block->Capacity);
	}

	void JsonValue::Grow(std::uint32_t capacity)
	{
		Block* block = GetBlock();
		std::uint32_t previousCapacity = (block != nullptr ? block->Capacity : 0);
		std::uint32_t size = (block != nullptr ? block->Size : 0);

		Block* newBlock = static_cast<Block*>(Allocate(GetBlockSize(_kind, capacity)));
		newBlock->Size = size;
		newBlock->Capacity = capacity;
		if (previousCapacity != 0) {
			std::memcpy(static_cast<void*>(newBlock + 1), static_cast<const void*>(block + 1), size * (_kind == Kind::Object ? sizeof(Member) : sizeof(JsonValue)));
#if defined(DEATH_DEBUG)
			// References to items aren't valid anymore, so make it obvious if any is still used
			std::memset(static_cast<void*>(block + 1), 0xDD, size * (_kind == Kind::Object ? sizeof(Member) : sizeof(JsonValue)));
#endif
			std::free(block);
		}
		Store(PayloadOffset, newBlock);
		RebuildIndex();
	}

	JsonValue* JsonValue::AddItem()
	{
		Block* block = GetBlock();
		if (block == nullptr || block->Size == block->Capacity) {
			std::uint32_t capacity = (block != nullptr ? block->Capacity : 0);
			DEATH_ASSERT(capacity < UINT32_MAX / 8, "Too many items", GetItems());
			Grow(capacity < 4 ? 4 : capacity * 2);
			block = GetBlock();
		}
		std::uint32_t index = block->Size++;
		return (_kind == Kind::Object ? reinterpret_cast<JsonValue*>(GetMemberData() + index) : GetItems() + index);
	}

	std::uint32_t JsonValue::FindIndex(StringView name) const noexcept
	{
		if (_kind != Kind::Object) {
			return NotFound;
		}
		Block* block = GetBlock();
		if (block == nullptr) {
			return NotFound;
		}

		const Member* members = GetMemberData();
		if (block->Capacity < MinIndexedCapacity) {
			std::size_t size = name.size();
			if DEATH_LIKELY(size <= MaxShortLength) {
				// The same name is always stored directly, so nothing else has to be compared
				const char* data = name.data();
				for (std::uint32_t i = block->Size; i > 0; i--) {
					const JsonValue& other = members[i - 1].Name;
					if (other._shortLength == size && other._kind == Kind::ShortString && IsSameText(other._data, data, size)) {
						return i - 1;
					}
				}
				return NotFound;
			}
			for (std::uint32_t i = block->Size; i > 0; i--) {
				if (members[i - 1].Name.AsString() == name) {
					return i - 1;
				}
			}
			return NotFound;
		}

		std::uint32_t mask;
		const std::uint32_t* table = GetIndexTable(block, mask);
		for (std::uint32_t slot = GetHash(name) & mask; table[slot] != 0; slot = (slot + 1) & mask) {
			std::uint32_t index = table[slot] - 1;
			if (members[index].Name.AsString() == name) {
				return index;
			}
		}
		return NotFound;
	}

	void JsonValue::AddToIndex(Block* block, std::uint32_t index) noexcept
	{
		if (block->Capacity < MinIndexedCapacity) {
			return;
		}
		std::uint32_t mask;
		std::uint32_t* table = GetIndexTable(block, mask);
		const Member* members = reinterpret_cast<const Member*>(block + 1);
		StringView name = members[index].Name.AsString();
		std::uint32_t slot = GetHash(name) & mask;
		while (table[slot] != 0) {
			if (members[table[slot] - 1].Name.AsString() == name) {
				// The last member with the same name should be found
				break;
			}
			slot = (slot + 1) & mask;
		}
		table[slot] = index + 1;
	}

	void JsonValue::RebuildIndex() noexcept
	{
		Block* block = GetBlock();
		if (_kind != Kind::Object || block->Capacity < MinIndexedCapacity) {
			return;
		}
		std::uint32_t mask;
		std::uint32_t* table = GetIndexTable(block, mask);
		std::memset(table, 0, (std::size_t(mask) + 1) * sizeof(std::uint32_t));
		for (std::uint32_t i = 0; i < block->Size; i++) {
			AddToIndex(block, i);
		}
	}

	// Has to be called before the member is removed
	void JsonValue::RemoveFromIndex(std::uint32_t index) noexcept
	{
		Block* block = GetBlock();
		if (block->Capacity < MinIndexedCapacity) {
			return;
		}
		std::uint32_t mask;
		std::uint32_t* table = GetIndexTable(block, mask);
		const Member* members = GetMemberData();
		StringView name = members[index].Name.AsString();

		std::uint32_t slot = GetHash(name) & mask;
		while (members[table[slot] - 1].Name.AsString() != name) {
			slot = (slot + 1) & mask;
		}
		if (table[slot] == index + 1) {
			// The previous member with the same name can be found again
			std::uint32_t previous = index;
			while (previous > 0 && members[previous - 1].Name.AsString() != name) {
				previous--;
			}
			table[slot] = previous;
			if (previous == 0) {
				// The slot is free now, so the following ones have to be moved if they could be closer to where they belong
				std::uint32_t next = slot;
				while (table[next = (next + 1) & mask] != 0) {
					std::uint32_t home = GetHash(members[table[next] - 1].Name.AsString()) & mask;
					if (((next - home) & mask) >= ((next - slot) & mask)) {
						table[slot] = table[next];
						table[next] = 0;
						slot = next;
					}
				}
			}
		}
		for (std::uint32_t i = 0; i <= mask; i++) {
			table[i] -= (table[i] > index + 1 ? 1 : 0);
		}
	}

	bool JsonValue::ReadBool(bool& value) const noexcept
	{
		if (_kind != Kind::True && _kind != Kind::False) {
			return false;
		}
		value = (_kind == Kind::True);
		return true;
	}

	bool JsonValue::ReadInteger(bool& isNegative, std::uint64_t& magnitude) const noexcept
	{
		switch (_kind) {
			case Kind::Integer: {
				std::int64_t value = Load<std::int64_t>(PayloadOffset);
				isNegative = (value < 0);
				magnitude = (value < 0 ? 0 - std::uint64_t(value) : std::uint64_t(value));
				return true;
			}
			case Kind::Unsigned:
				isNegative = false;
				magnitude = Load<std::uint64_t>(PayloadOffset);
				return true;
			case Kind::Double:
				return ToExactInteger(Load<double>(PayloadOffset), isNegative, magnitude);
			case Kind::Float:
				return ToExactInteger(double(Load<float>(PayloadOffset)), isNegative, magnitude);
			default:
				return false;
		}
	}

	bool JsonValue::ReadDouble(double& value) const noexcept
	{
		double number;
		switch (_kind) {
			case Kind::Integer: number = double(Load<std::int64_t>(PayloadOffset)); break;
			case Kind::Unsigned: number = double(Load<std::uint64_t>(PayloadOffset)); break;
			case Kind::Double: number = Load<double>(PayloadOffset); break;
			case Kind::Float: number = double(Load<float>(PayloadOffset)); break;
			default: return false;
		}
		if (!IsFiniteNumber(number)) {
			return false;
		}
		value = number;
		return true;
	}

	bool JsonValue::ReadString(StringView& value) const noexcept
	{
		if (_kind == Kind::ShortString) {
			value = StringView{_data, _shortLength, StringViewFlags::NullTerminated};
			return true;
		}
		if (_kind == Kind::LongString || _kind == Kind::GlobalString) {
			value = StringView{Load<const char*>(PayloadOffset), Load<std::uint32_t>(LengthOffset),
				_kind == Kind::GlobalString ? StringViewFlags::Global | StringViewFlags::NullTerminated : StringViewFlags::NullTerminated};
			return true;
		}
		return false;
	}

	std::size_t JsonValue::GetShortLength(std::size_t limit) const noexcept
	{
		// Only an estimate, it's not important if some characters have to be escaped
		switch (_kind) {
			case Kind::ShortString:
			case Kind::GlobalString:
			case Kind::LongString:
				return AsString().size() + 2;
			case Kind::Integer:
			case Kind::Unsigned:
			case Kind::Double:
			case Kind::Float:
				return 8;
			case Kind::Array:
			case Kind::Object:
				return (IsEmpty() ? 2 : limit);
			default:
				return 5;
		}
	}

	void JsonValue::WriteTo(JsonWriter& writer) const
	{
		switch (_kind) {
			case Kind::Null: writer.WriteNull(); break;
			case Kind::False: writer.Write(false); break;
			case Kind::True: writer.Write(true); break;
			case Kind::Integer: writer.Write(Load<std::int64_t>(PayloadOffset)); break;
			case Kind::Unsigned: writer.Write(Load<std::uint64_t>(PayloadOffset)); break;
			case Kind::Double: writer.Write(Load<double>(PayloadOffset)); break;
			case Kind::Float: writer.Write(Load<float>(PayloadOffset)); break;
			case Kind::ShortString:
			case Kind::GlobalString:
			case Kind::LongString: writer.Write(AsString()); break;
			case Kind::Array: {
				// Short lists of simple values are easier to read on a single line
				constexpr std::size_t MaxLineLength = 100;
				bool isShort = ((writer.GetFlags() & (JsonWriteFlags::Indented | JsonWriteFlags::ExpandArrays)) == JsonWriteFlags::Indented);
				std::size_t length = 0;
				for (std::size_t i = 0; i < Size() && isShort; i++) {
					length += GetItems()[i].GetShortLength(MaxLineLength) + 2;
					isShort = (length <= MaxLineLength);
				}
				writer.BeginArray(isShort ? JsonLayout::SingleLine : JsonLayout::MultiLine);
				for (const JsonValue& item : GetElements()) {
					item.WriteTo(writer);
				}
				writer.EndArray();
				break;
			}
			case Kind::Object: {
				writer.BeginObject();
				for (auto member : GetMembers()) {
					writer.WriteName(member.Name);
					member.Value.WriteTo(writer);
				}
				writer.EndObject();
				break;
			}
		}
	}

	String JsonValue::ToString() const
	{
		return ToString(JsonWriteFlags::None);
	}

	String JsonValue::ToString(JsonWriteFlags flags) const
	{
		JsonWriter writer{flags};
		WriteTo(writer);
		return Death::move(writer).ToString();
	}

	bool JsonValue::operator==(const JsonValue& other) const noexcept
	{
		JsonType type = GetType();
		if (type != other.GetType()) {
			return false;
		}
		switch (type) {
			case JsonType::Null:
				return true;
			case JsonType::Bool:
				return (_kind == other._kind);
			case JsonType::Number: {
				bool isNegative, isOtherNegative;
				std::uint64_t magnitude, otherMagnitude;
				bool isInteger = ReadInteger(isNegative, magnitude);
				if (isInteger != other.ReadInteger(isOtherNegative, otherMagnitude)) {
					return false;
				}
				if (isInteger) {
					return (magnitude == otherMagnitude && (isNegative == isOtherNegative || magnitude == 0));
				}
				if (_kind == Kind::Float || other._kind == Kind::Float) {
					// The other one was most likely created from the same number, but with fewer digits
					float value, otherValue;
					return (TryGet(value) && other.TryGet(otherValue) && value == otherValue);
				}
				return (Load<std::uint64_t>(PayloadOffset) == other.Load<std::uint64_t>(PayloadOffset));
			}
			case JsonType::String:
				return (AsString() == other.AsString());
			case JsonType::Array: {
				std::size_t size = Size();
				if (size != other.Size()) {
					return false;
				}
				for (std::size_t i = 0; i < size; i++) {
					if (GetItems()[i] != other.GetItems()[i]) {
						return false;
					}
				}
				return true;
			}
			default: {
				// Each pair of values has to be compared only once, otherwise the time would double with each level of nesting
				std::size_t count = 0, otherCount = 0;
				for (auto member : GetMembers()) {
					if (Find(member.Name) == &member.Value) {
						const JsonValue* value = other.Find(member.Name);
						if (value == nullptr || *value != member.Value) {
							return false;
						}
						count++;
					}
				}
				for (auto member : other.GetMembers()) {
					otherCount += (other.Find(member.Name) == &member.Value ? 1 : 0);
				}
				return (count == otherCount);
			}
		}
	}

}}
