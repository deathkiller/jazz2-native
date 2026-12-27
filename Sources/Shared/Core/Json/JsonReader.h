#pragma once

/** @file
	@brief Class @ref Death::Json::JsonReader
*/

#include "Json.h"
#include "JsonDocument.h"
#include "Implementation/JsonGetters.h"
#include "Implementation/JsonScanner.h"
#include "../../Containers/SmallVector.h"
#include "../../Containers/String.h"
#include "../../Containers/StringView.h"

#include <type_traits>

namespace Death { namespace Json {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	/**
		@brief Goes through JSON value by value without keeping it in memory

		It's intended for texts that are too large for @ref JsonDocument, or if only a small part of the text is needed. Only the
		current value is kept in memory when a stream is read, so there's no limit for size of the whole text.

		@section Json-JsonReader-usage Usage

		The reader always stays in front of a value. It can be entered if it's an array or an object, read, or skipped. A value that
		wasn't read is skipped automatically:

		@code{.cpp}
		JsonReader reader{*stream};
		StringView name;
		JsonDocument event;

		if (reader.BeginObject()) {
			while (reader.NextMember(name)) {
				if (name == "traceEvents"_s && reader.BeginArray()) {
					while (reader.NextElement()) {
						if (reader.ReadValue(event)) {
							ProcessEvent(event.GetRoot());
						}
					}
				}
			}
		}
		if (!reader.Finish()) {
			LOGE("The trace is damaged: {}", reader.GetError().ToString());
		}
		@endcode

		Once an array or an object is entered, its items have to be requested until there are none, or @ref Leave() has to be called.
		After an error, all methods return `false`, so it's enough to check it at the end.

		Only what is really read is checked completely. Text of skipped values can contain errors that aren't reported.
	*/
	class JsonReader
	{
	public:
		/** @brief Creates a reader of a text, it has to stay valid as long as the reader is used */
		explicit JsonReader(Containers::StringView text, JsonReadFlags flags = JsonReadFlags::None);
		/** @brief Creates a reader of a stream, it has to exist as long as the reader is used */
		explicit JsonReader(IO::Stream& stream, JsonReadFlags flags = JsonReadFlags::None);
		~JsonReader();

		JsonReader(const JsonReader&) = delete;
		JsonReader& operator=(const JsonReader&) = delete;

		/** @brief Returns `true` if there's a value that wasn't read yet */
		bool HasValue() noexcept {
			return Start();
		}
		/** @brief Returns type of the value that will be read, @ref JsonType::Null also if there's none */
		JsonType GetType() noexcept;

		/** @brief Enters an object, returns `false` if the value isn't an object, it can be read in a different way then */
		bool BeginObject() {
			return (Start() && GetToken() == '{' && Begin(true));
		}
		/** @brief Enters an array, returns `false` if the value isn't an array, it can be read in a different way then */
		bool BeginArray() {
			return (Start() && GetToken() == '[' && Begin(false));
		}
		/**
			@brief Moves to the next member of the current object

			The name is valid until another method is called. At the end of the object, `false` is returned and the reader
			continues in the array or object that contains it.
		*/
		bool NextMember(Containers::StringView& name);
		/**
			@brief Moves to the next item of the current array

			At the end of the array, `false` is returned and the reader continues in the array or object that contains it.
		*/
		bool NextElement();
		/** @brief Skips the rest of the current array or object */
		bool Leave();

		/**
			@brief Reads a value if it has the matching type, otherwise `false` is returned and the value can be read in a different way

			The type can be a boolean, any number, @relativeref{Death::Containers,String} or @relativeref{Death::Containers,StringView}.
			The view is valid until another method is called. Numbers are read only if they fit into the type, see @ref JsonElement::TryGet().
		*/
		template<class T> bool TryRead(T& value)
		{
			constexpr bool IsString = (std::is_same<T, Containers::StringView>::value || std::is_same<T, Containers::String>::value);
			ScalarView scalar;
			if (!Start() || (GetToken() == '"') != IsString || !PeekScalar(scalar, std::is_integral<T>::value) || !scalar.TryGet(value)) {
				return false;
			}
			_hasValue = false;
			return true;
		}
		/**
			@brief Reads a whole array of numbers and appends them to @p output

			It's much faster than to read the items one by one. An item that isn't a number or doesn't fit into the type, for example
			`null`, is replaced with @p fallback, so indices of the others don't change. If the value isn't an array, `false` is returned and it
			can be read in a different way. After an error, `false` is returned too and only a part of the items was added.

			The type can be `std::int32_t`, `std::uint32_t`, `std::int64_t`, `std::uint64_t`, `float` or `double`.
		*/
		template<class T> bool ReadArray(Containers::SmallVectorImpl<T>& output, typename std::common_type<T>::type fallback = T());
		/** @brief Reads a value of any type with everything in it, the document is valid until another method is called */
		bool ReadValue(JsonDocument& document);
		/** @brief Skips a value of any type */
		bool Skip();

		/** @brief Checks that nothing else follows after the root value, returns `false` also if there was any error */
		bool Finish();

		/** @brief Returns `true` if the text can't be read */
		bool HasFailed() const noexcept {
			return (_error.Code != JsonErrorCode::None);
		}
		/** @brief Returns description of the error */
		const JsonError& GetError() const noexcept {
			return _error;
		}
		/** @brief Returns number of arrays and objects that were entered */
		std::int32_t GetDepth() const noexcept {
			return std::int32_t(_levels.size());
		}
		/** @brief Returns offset of the current position from the beginning of the text in bytes */
		std::uint64_t GetOffset() const noexcept {
			return _scanner.GetBase() + _position;
		}

	private:
		// Scalar that was found in the text, but not converted yet
		class ScalarView : public Implementation::JsonGetters<ScalarView>
		{
			friend class Implementation::JsonGetters<ScalarView>;
			friend class JsonReader;

		public:
			ScalarView() noexcept
				: _item(0), _text(nullptr) {}

		private:
			std::uint64_t _item;
			const char* _text;
			Containers::StringView _string;

			bool ReadBool(bool& value) const noexcept;
			bool ReadInteger(bool& isNegative, std::uint64_t& magnitude) const noexcept {
				return Implementation::ReadJsonInteger(_item, _text, isNegative, magnitude);
			}
			bool ReadDouble(double& value) const noexcept {
				return Implementation::ReadJsonDouble(_item, _text, value);
			}
			bool ReadString(Containers::StringView& value) const noexcept;
		};

		struct Level {
			bool IsObject;
			bool HasItems;
		};

		Implementation::JsonScanner _scanner;
		Implementation::JsonBuffer<char> _decoded;
		Containers::SmallVector<Level, 16> _levels;
		std::size_t _position;		// Of the current value, or of the last token
		bool _hasStarted;
		bool _hasValue;
		JsonError _error;

		bool Start() noexcept {
			return (_hasValue || StartFirst());
		}
		bool StartFirst() noexcept;
		bool Begin(bool isObject);
		bool Next(std::size_t keepFrom, std::size_t& dropped);
		bool NextItem(char closingBracket);
		bool PeekScalar(ScalarView& scalar, bool isInteger);
		bool ReadText(Containers::StringView& value, std::size_t& keepFrom);
		bool Fail(JsonErrorCode code, std::size_t position) {
			return Fail(code, position, position);
		}
		bool Fail(JsonErrorCode code, std::size_t begin, std::size_t position);
		char GetToken() const noexcept {
			return _scanner.GetText()[_position];
		}
	};

}}
