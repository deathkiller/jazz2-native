#pragma once

/** @file
	@brief Class @ref Death::Json::JsonEditor
*/

#include "Json.h"
#include "JsonValue.h"
#include "../../Containers/ArrayView.h"
#include "../../Containers/String.h"
#include "../../Containers/StringView.h"

#include <initializer_list>

namespace Death { namespace Json {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	/**
		@brief Changes values in an existing JSON text and keeps everything else as it is

		It's intended for files that are written by an application, but can be edited also by hand. Only the text of values that really
		differ is replaced, so comments, order of members, white space and even the way numbers are written stay the same, byte for byte.

		@section Json-JsonEditor-usage Usage

		Values can be changed one by one by their path:

		@code{.cpp}
		JsonEditor editor;
		if (editor.Open(text)) {
			editor.Set({"MaxPlayerCount"_s}, 32);
			editor.Set({"BannedIPAddresses"_s, "192.168.0.1"_s}, "Cheating"_s);
			editor.Remove({"Password"_s});
			Save(editor.GetText());
		}
		@endcode

		Or the text can be updated to match a whole value, the differences are found automatically then:

		@code{.cpp}
		JsonValue settings = editor.GetValue();
		// ... change anything in the settings ...
		editor.Update(settings);
		@endcode

		New items follow the style of the surrounding text --- its indentation and line breaks, and whether the items are on separate lines.
		New members are added to the end of the object. A comment on the same line as a removed item is removed with it, comments on
		other lines are always kept.

		The text is read with @ref JsonReadFlags::Relaxed.
	*/
	class JsonEditor
	{
	public:
		/** @brief Path to a value from the root, it consists of names of members and indices of items in arrays */
		using Path = Containers::ArrayView<const Containers::StringView>;

		/** @brief Creates an editor of an empty object */
		JsonEditor();
		~JsonEditor();

		JsonEditor(JsonEditor&&) noexcept;
		JsonEditor& operator=(JsonEditor&&) noexcept;

		/**
			@brief Opens a text, it has to contain an object or an array

			Returns `false` if the text can't be read, see @ref GetError(). The previous text is kept then.
		*/
		bool Open(Containers::String text);
		/** @brief Returns description of the last error */
		const JsonError& GetError() const noexcept {
			return _error;
		}

		/** @brief Returns the current text */
		Containers::StringView GetText() const noexcept {
			return _text;
		}
		/** @brief Returns the current content of the text */
		const JsonValue& GetValue() const noexcept {
			return _value;
		}
		/** @brief Returns `true` if the text was changed since it was opened */
		bool IsChanged() const noexcept {
			return _isChanged;
		}

		/**
			@brief Sets order of names in newly added objects

			Members with these names are written first and in this order, the others follow in the order they have in the value.
			The views have to stay valid as long as the editor is used.
		*/
		void SetNameOrder(Containers::ArrayView<const Containers::StringView> names) noexcept {
			_nameOrder = names;
		}

		/**
			@brief Sets a value, all missing objects on the way to it are added

			If the last part of the path is an index equal to the size of the array, a new item is added. Returns `false` if the path
			goes through a value that isn't an object or an array, or if the index is out of range. Nothing is changed then.
		*/
		bool Set(Path path, JsonValue value);
		/** @overload */
		bool Set(std::initializer_list<Containers::StringView> path, JsonValue value) {
			return Set(Path{path.begin(), path.size()}, Death::move(value));
		}
		/** @brief Removes a value, returns `false` if there's none */
		bool Remove(Path path);
		/** @overload */
		bool Remove(std::initializer_list<Containers::StringView> path) {
			return Remove(Path{path.begin(), path.size()});
		}

		/**
			@brief Changes the text so that it contains another value

			The new value has to be of the same type as the root. If there are more changes, it's faster than to call @ref Set() for each
			of them. The text is read again afterwards and compared with the value, so if it returns `true`, the text is surely correct.
			Otherwise, the text is not changed.
		*/
		bool Update(const JsonValue& value);

	private:
		Containers::String _text;
		JsonValue _value;
		Containers::ArrayView<const Containers::StringView> _nameOrder;
		JsonError _error;
		bool _isChanged;

		static JsonValue* FindValue(JsonValue& root, Path path);
		static bool TryParseIndex(Containers::StringView text, std::size_t& index);
	};

}}
