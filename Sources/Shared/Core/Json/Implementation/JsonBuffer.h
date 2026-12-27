#pragma once

#include "../../../Common.h"

#include <cstdlib>
#include <cstring>

namespace Death { namespace Json { namespace Implementation {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	// Copies up to 16 bytes, which is much faster than to call a function for each short string
	DEATH_ALWAYS_INLINE void CopyShort(char* destination, const char* source, std::size_t size) noexcept
	{
		if (size >= 8) {
			std::uint64_t first, last;
			std::memcpy(&first, source, 8);
			std::memcpy(&last, source + size - 8, 8);
			std::memcpy(destination, &first, 8);
			std::memcpy(destination + size - 8, &last, 8);
		} else if (size >= 4) {
			std::uint32_t first, last;
			std::memcpy(&first, source, 4);
			std::memcpy(&last, source + size - 4, 4);
			std::memcpy(destination, &first, 4);
			std::memcpy(destination + size - 4, &last, 4);
		} else if (size > 0) {
			destination[0] = source[0];
			destination[size / 2] = source[size / 2];
			destination[size - 1] = source[size - 1];
		}
	}

	// Compares two strings of the same length, names are mostly so short that it's faster than to call a function
	DEATH_ALWAYS_INLINE bool IsSameText(const char* a, const char* b, std::size_t size) noexcept
	{
		if DEATH_UNLIKELY(size > 16) {
			return (std::memcmp(a, b, size) == 0);
		}
		if (size >= 8) {
			std::uint64_t firstA, lastA, firstB, lastB;
			std::memcpy(&firstA, a, 8);
			std::memcpy(&lastA, a + size - 8, 8);
			std::memcpy(&firstB, b, 8);
			std::memcpy(&lastB, b + size - 8, 8);
			return (((firstA ^ firstB) | (lastA ^ lastB)) == 0);
		}
		if (size >= 4) {
			std::uint32_t firstA, lastA, firstB, lastB;
			std::memcpy(&firstA, a, 4);
			std::memcpy(&lastA, a + size - 4, 4);
			std::memcpy(&firstB, b, 4);
			std::memcpy(&lastB, b + size - 4, 4);
			return (((firstA ^ firstB) | (lastA ^ lastB)) == 0);
		}
		return (size == 0 || (a[0] == b[0] && a[size / 2] == b[size / 2] && a[size - 1] == b[size - 1]));
	}

	// Growable memory of trivial items. Its content is never initialized, and it reports failures instead of ending the process.
	template<class T>
	class JsonBuffer
	{
	public:
		JsonBuffer() noexcept
			: _data(nullptr), _capacity(0) {}

		JsonBuffer(JsonBuffer&& other) noexcept
			: _data(other._data), _capacity(other._capacity)
		{
			other._data = nullptr;
			other._capacity = 0;
		}

		~JsonBuffer() {
			std::free(_data);
		}

		JsonBuffer(const JsonBuffer&) = delete;
		JsonBuffer& operator=(const JsonBuffer&) = delete;

		JsonBuffer& operator=(JsonBuffer&& other) noexcept
		{
			T* data = _data;
			std::size_t capacity = _capacity;
			_data = other._data;
			_capacity = other._capacity;
			other._data = data;
			other._capacity = capacity;
			return *this;
		}

		T* data() noexcept {
			return _data;
		}
		const T* data() const noexcept {
			return _data;
		}
		std::size_t capacity() const noexcept {
			return _capacity;
		}

		// Changes the capacity and keeps the content
		bool Resize(std::size_t capacity) noexcept
		{
			if (capacity == 0) {
				std::free(_data);
				_data = nullptr;
				_capacity = 0;
				return true;
			}
			if (capacity > SIZE_MAX / sizeof(T)) {
				return false;
			}
			T* data = static_cast<T*>(std::realloc(static_cast<void*>(_data), capacity * sizeof(T)));
			if (data == nullptr) {
				return false;
			}
			_data = data;
			_capacity = capacity;
			return true;
		}

		// Hands the memory over, it has to be released by `std::free()`
		T* Release() noexcept
		{
			T* data = _data;
			_data = nullptr;
			_capacity = 0;
			return data;
		}

		// Makes sure that at least `required` items fit, it grows geometrically
		DEATH_ALWAYS_INLINE bool Reserve(std::size_t required) noexcept
		{
			return (required <= _capacity || Grow(required));
		}

	private:
		T* _data;
		std::size_t _capacity;

		DEATH_NEVER_INLINE bool Grow(std::size_t required) noexcept
		{
			std::size_t capacity = _capacity + _capacity / 2 + 16;
			return (Resize(capacity > required ? capacity : required) || Resize(required));
		}
	};

}}}
