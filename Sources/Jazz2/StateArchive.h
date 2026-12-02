#pragma once

#include "../Main.h"

#include <IO/Stream.h>

#include <type_traits>

namespace Jazz2
{
	/**
		@brief Reads or writes a state with the same code

		Each method writes the value when saving and assigns it when loading, so a single function describes the format
		for both directions. The encodings match the methods of @ref Death::IO::Stream with the same name. A read past
		the end of the stream sets @ref HasError() and yields zeros.
	*/
	class StateArchive
	{
	public:
		StateArchive(Death::IO::Stream& stream, bool loading);

		StateArchive(const StateArchive&) = delete;
		StateArchive& operator=(const StateArchive&) = delete;

		/** @brief Returns `true` if the archive reads the state */
		bool IsLoading() const;
		/** @brief Returns `true` if the archive writes the state */
		bool IsSaving() const;
		/** @brief Returns `true` if a read went past the end of the stream or the data was found invalid */
		bool HasError() const;
		/** @brief Marks the data as invalid */
		void SetError();
		/** @brief Returns the underlying stream */
		Death::IO::Stream& GetStream();
		/** @brief Returns the number of bytes left to read */
		std::int64_t GetRemainingBytes() const;

		/**
		 * @brief Reads or writes a trivial value in native byte order
		 *
		 * @p S is the stored type, the value itself by default.
		 */
		template<typename S = void, typename T>
		void Value(T& value)
		{
			using Stored = std::conditional_t<std::is_void_v<S>, T, S>;
			if (_loading) {
				value = (CanRead(sizeof(Stored)) ? static_cast<T>(_stream.ReadValue<Stored>()) : T{});
			} else {
				_stream.WriteValue<Stored>(static_cast<Stored>(value));
			}
		}

		/**
		 * @brief Reads or writes a 2, 4 or 8 bytes long value as little-endian
		 *
		 * @p S is the stored type, the value itself by default.
		 */
		template<typename S = void, typename T>
		void ValueAsLE(T& value)
		{
			using Stored = std::conditional_t<std::is_void_v<S>, T, S>;
			if (_loading) {
				value = (CanRead(sizeof(Stored)) ? static_cast<T>(_stream.ReadValueAsLE<Stored>()) : T{});
			} else {
				_stream.WriteValueAsLE<Stored>(static_cast<Stored>(value));
			}
		}

		/** @brief Reads or writes a value as a variable-length 32-bit integer */
		template<typename T>
		void VariableInt32(T& value)
		{
			std::int32_t stored = static_cast<std::int32_t>(value);
			VariableInt32Impl(stored);
			value = static_cast<T>(stored);
		}

		/** @brief Reads or writes a value as a variable-length 32-bit unsigned integer */
		template<typename T>
		void VariableUint32(T& value)
		{
			std::uint32_t stored = static_cast<std::uint32_t>(value);
			VariableUint32Impl(stored);
			value = static_cast<T>(stored);
		}

		/** @brief Reads or writes a value as a variable-length 64-bit integer */
		template<typename T>
		void VariableInt64(T& value)
		{
			std::int64_t stored = static_cast<std::int64_t>(value);
			VariableInt64Impl(stored);
			value = static_cast<T>(stored);
		}

		/** @brief Reads or writes a value as a variable-length 64-bit unsigned integer */
		template<typename T>
		void VariableUint64(T& value)
		{
			std::uint64_t stored = static_cast<std::uint64_t>(value);
			VariableUint64Impl(stored);
			value = static_cast<T>(stored);
		}

		/** @brief Reads or writes a boolean as one byte, `0` or `1` */
		void Bool(bool& value);

		/**
		 * @brief Reads or writes booleans packed into one byte
		 *
		 * The first one is the lowest bit.
		 */
		template<typename... B>
		void Flags8(B&... bits)
		{
			static_assert(sizeof...(B) <= 8, "Flags8() takes at most 8 values");
			std::uint8_t flags = 0;
			if (!_loading) {
				std::int32_t i = 0;
				((flags |= (bits ? std::uint8_t(1u << i) : std::uint8_t(0)), i++), ...);
			}
			Value(flags);
			if (_loading) {
				std::int32_t i = 0;
				((bits = ((flags >> i) & 1) != 0, i++), ...);
			}
		}

		/** @brief Reads or writes raw bytes */
		void Bytes(void* data, std::int64_t size);

		/**
		 * @brief Reads or writes the number of items that follow as a variable-length 32-bit unsigned integer
		 *
		 * When loading, a count that the rest of the stream can't hold with at least @p minBytesPerItem bytes
		 * per item sets @ref HasError() and becomes `0`.
		 */
		template<typename T>
		void Count(T& count, std::uint32_t minBytesPerItem = 1)
		{
			std::uint32_t stored = static_cast<std::uint32_t>(count);
			CountImpl(stored, minBytesPerItem);
			count = static_cast<T>(stored);
		}

	private:
		Death::IO::Stream& _stream;
		std::int64_t _end;
		bool _loading;
		bool _error;

		bool CanRead(std::int64_t size);
		void VariableInt32Impl(std::int32_t& value);
		void VariableUint32Impl(std::uint32_t& value);
		void VariableInt64Impl(std::int64_t& value);
		void VariableUint64Impl(std::uint64_t& value);
		void CountImpl(std::uint32_t& count, std::uint32_t minBytesPerItem);
		void CheckVariableRead();
	};
}
