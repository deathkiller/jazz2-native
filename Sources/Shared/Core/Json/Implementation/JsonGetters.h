#pragma once

#include "../Json.h"
#include "../../../Containers/StringView.h"

#include <limits>
#include <type_traits>

namespace Death { namespace Json { namespace Implementation {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	template<class T> class JsonGetters
	{
	public:
		/** @brief Returns `true` if the value is `null` or doesn't exist */
		bool IsNull() const noexcept {
			return (Self().GetType() == JsonType::Null);
		}
		/** @brief Returns `true` if the value is a boolean */
		bool IsBool() const noexcept {
			return (Self().GetType() == JsonType::Bool);
		}
		/** @brief Returns `true` if the value is a number */
		bool IsNumber() const noexcept {
			return (Self().GetType() == JsonType::Number);
		}
		/** @brief Returns `true` if the value is a string */
		bool IsString() const noexcept {
			return (Self().GetType() == JsonType::String);
		}
		/** @brief Returns `true` if the value is an array */
		bool IsArray() const noexcept {
			return (Self().GetType() == JsonType::Array);
		}
		/** @brief Returns `true` if the value is an object */
		bool IsObject() const noexcept {
			return (Self().GetType() == JsonType::Object);
		}

		/** @{ @name Getters with a fallback */

		/** @brief Returns the boolean, or @p fallback if the value has a different type */
		bool AsBool(bool fallback = false) const noexcept {
			return As(fallback);
		}
		/** @brief Returns the number, or @p fallback if the value has a different type, has a fractional part or doesn't fit */
		std::int32_t AsInt32(std::int32_t fallback = 0) const noexcept {
			return As(fallback);
		}
		/** @copydoc AsInt32() */
		std::uint32_t AsUInt32(std::uint32_t fallback = 0) const noexcept {
			return As(fallback);
		}
		/** @copydoc AsInt32() */
		std::int64_t AsInt64(std::int64_t fallback = 0) const noexcept {
			return As(fallback);
		}
		/** @copydoc AsInt32() */
		std::uint64_t AsUInt64(std::uint64_t fallback = 0) const noexcept {
			return As(fallback);
		}
		/** @brief Returns the number, or @p fallback if the value has a different type or is out of range, so it's always finite */
		float AsFloat(float fallback = 0.0f) const noexcept {
			return As(fallback);
		}
		/** @copydoc AsFloat() */
		double AsDouble(double fallback = 0.0) const noexcept {
			return As(fallback);
		}
		/** @brief Returns the string, or @p fallback if the value has a different type */
		Containers::StringView AsString(Containers::StringView fallback = {}) const noexcept {
			return As(fallback);
		}

		/** @} */

		/** @{ @name Getters that report whether the type matches */

		/** @brief Returns `true` and the boolean if the value is one, @p value is left as it is otherwise */
		bool TryGet(bool& value) const noexcept {
			return Self().ReadBool(value);
		}

		/**
			@brief Returns `true` and the number if the value is one without a fractional part and fits, @p value is left as it is otherwise

			Numbers like `10.0` or `1e3` are accepted as well.
		*/
		template<class U, typename std::enable_if<std::is_integral<U>::value && !std::is_same<U, bool>::value, int>::type = 0>
		bool TryGet(U& value) const noexcept {
			bool isNegative; std::uint64_t magnitude;
			if (!Self().ReadInteger(isNegative, magnitude)) {
				return false;
			}
			constexpr std::uint64_t Max = std::uint64_t((std::numeric_limits<U>::max)());
			if (isNegative) {
				if (magnitude > (std::is_signed<U>::value ? Max + 1 : 0)) {
					return false;
				}
				value = U(std::int64_t(0 - magnitude));
			} else {
				if (magnitude > Max) {
					return false;
				}
				value = U(magnitude);
			}
			return true;
		}

		/** @brief Returns `true` and the number if the value is a finite one, @p value is left as it is otherwise */
		bool TryGet(double& value) const noexcept {
			return Self().ReadDouble(value);
		}

		/** @overload */
		bool TryGet(float& value) const noexcept {
			double number;
			constexpr double Max = double((std::numeric_limits<float>::max)());
			if (!Self().ReadDouble(number) || number > Max || number < -Max) {
				return false;
			}
			value = float(number);
			return true;
		}

		/** @brief Returns `true` and the string if the value is one, @p value is left as it is otherwise */
		bool TryGet(Containers::StringView& value) const noexcept {
			return Self().ReadString(value);
		}

		/** @overload */
		bool TryGet(Containers::String& value) const {
			Containers::StringView view;
			if (!Self().ReadString(view)) {
				return false;
			}
			value = Containers::String{view};
			return true;
		}

		/** @brief Returns `true` and the value of a member if it has the matching type, see the other overloads */
		template<class U> bool TryGet(Containers::StringView name, U& value) const {
			return Self()[name].TryGet(value);
		}

		/** @} */

		/** @{ @name Getters of members with a fallback */

		/** @brief Returns the boolean in a member, or @p fallback if it doesn't exist or has a different type */
		bool GetBool(Containers::StringView name, bool fallback = false) const noexcept {
			return Self()[name].AsBool(fallback);
		}
		/** @brief Returns the number in a member, or @p fallback if it doesn't exist, has a different type or a fractional part, or doesn't fit */
		std::int32_t GetInt32(Containers::StringView name, std::int32_t fallback = 0) const noexcept {
			return Self()[name].AsInt32(fallback);
		}
		/** @copydoc GetInt32() */
		std::uint32_t GetUInt32(Containers::StringView name, std::uint32_t fallback = 0) const noexcept {
			return Self()[name].AsUInt32(fallback);
		}
		/** @copydoc GetInt32() */
		std::int64_t GetInt64(Containers::StringView name, std::int64_t fallback = 0) const noexcept {
			return Self()[name].AsInt64(fallback);
		}
		/** @copydoc GetInt32() */
		std::uint64_t GetUInt64(Containers::StringView name, std::uint64_t fallback = 0) const noexcept {
			return Self()[name].AsUInt64(fallback);
		}
		/** @brief Returns the number in a member, or @p fallback if it doesn't exist, has a different type or is out of range */
		float GetFloat(Containers::StringView name, float fallback = 0.0f) const noexcept {
			return Self()[name].AsFloat(fallback);
		}
		/** @copydoc GetFloat() */
		double GetDouble(Containers::StringView name, double fallback = 0.0) const noexcept {
			return Self()[name].AsDouble(fallback);
		}
		/** @brief Returns the string in a member, or @p fallback if it doesn't exist or has a different type */
		Containers::StringView GetString(Containers::StringView name, Containers::StringView fallback = {}) const noexcept {
			return Self()[name].AsString(fallback);
		}

		/** @} */

	protected:
		JsonGetters() = default;

	private:
		const T& Self() const noexcept {
			return static_cast<const T&>(*this);
		}

		template<class U> DEATH_ALWAYS_INLINE U As(U value) const noexcept {
			TryGet(value);
			return value;
		}
	};

}}}
