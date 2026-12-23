#include "JsonTextUpdater.h"

#if defined(WITH_MULTIPLAYER)

#include <algorithm>
#include <memory>
#include <string>

#include <Containers/SmallVector.h>

#include <jsoncpp/json.h>

using namespace Death::Containers;

namespace Jazz2::Utils
{
	namespace
	{
		constexpr std::size_t NotFound = std::size_t(-1);

		bool ParseText(const std::string& text, Json::Value& value)
		{
			Json::CharReaderBuilder builder;
			std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
			std::string errors;
			return reader->parse(text.data(), text.data() + text.size(), &value, &errors);
		}

		std::string ToCompactString(const Json::Value& value)
		{
			Json::StreamWriterBuilder builder;
			builder["indentation"] = "";
			builder["commentStyle"] = "None";
			builder["emitUTF8"] = true;
			// Null is a value of its own here, the writer leaves such members out by default
			builder["dropNullPlaceholders"] = false;
			return Json::writeString(builder, value);
		}

		std::string ToQuotedString(std::string_view value)
		{
			return ToCompactString(Json::Value(std::string(value)));
		}

		// Numbers read from a text have other types than those set by the application, so both are read from a text
		Json::Value Normalize(const Json::Value& value)
		{
			Json::Value result;
			ParseText(ToCompactString(value), result);
			return result;
		}

		class Updater
		{
		public:
			Updater(const std::string& text, ArrayView<const StringView> keyOrder)
				: _text(text), _keyOrder(keyOrder)
			{
				std::size_t firstLineEnd = text.find('\n');
				_newLine = (firstLineEnd != std::string::npos && firstLineEnd > 0 && text[firstLineEnd - 1] == '\r' ? "\r\n" : "\n");
			}

			bool Run(const Json::Value& oldValue, const Json::Value& newValue, std::string& result)
			{
				std::size_t start = (_text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0);
				start = SkipBlank(start);
				if (start >= _text.size() || _text[start] != '{') {
					return false;
				}

				Container root;
				if (!ScanContainer(start, root)) {
					return false;
				}
				_indentUnit = "\t";
				if (!root.Items.empty() && IsFirstOnLine(root.Items[0].Start)) {
					std::string indent = GetLineIndent(root.Items[0].Start);
					std::string rootIndent = GetLineIndent(start);
					if (indent.size() > rootIndent.size()) {
						_indentUnit = indent.substr(rootIndent.size());
					}
				}

				if (!UpdateObject(start, oldValue, newValue)) {
					return false;
				}

				std::stable_sort(_edits.begin(), _edits.end(), [](const Edit& a, const Edit& b) {
					return (a.Start < b.Start);
				});
				result.clear();
				std::size_t position = 0;
				for (const Edit& edit : _edits) {
					if (edit.Start < position) {
						return false;
					}
					result.append(_text, position, edit.Start - position);
					result.append(edit.Text);
					position = edit.End;
				}
				result.append(_text, position, std::string::npos);
				return true;
			}

		private:
			struct Item
			{
				std::string Key;
				std::size_t Start;		// Of the name of a member, or of the value in an array
				std::size_t ValueStart;
				std::size_t ValueEnd;
				std::size_t Comma;		// The one after it, NotFound if there's none
			};

			struct Container
			{
				SmallVector<Item, 0> Items;
				std::size_t Start;
				std::size_t End;		// Position of the closing bracket
			};

			struct Edit
			{
				std::size_t Start;
				std::size_t End;
				std::string Text;
			};

			const std::string& _text;
			ArrayView<const StringView> _keyOrder;
			std::string _newLine;
			std::string _indentUnit;
			SmallVector<Edit, 0> _edits;

			// Skips white space and comments
			std::size_t SkipBlank(std::size_t i) const
			{
				while (i < _text.size()) {
					char c = _text[i];
					if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
						i++;
					} else if (c == '/' && i + 1 < _text.size() && _text[i + 1] == '/') {
						while (i < _text.size() && _text[i] != '\n') {
							i++;
						}
					} else if (c == '/' && i + 1 < _text.size() && _text[i + 1] == '*') {
						std::size_t end = _text.find("*/", i + 2);
						i = (end == std::string::npos ? _text.size() : end + 2);
					} else {
						break;
					}
				}
				return i;
			}

			// Returns the position after a string
			std::size_t SkipString(std::size_t i) const
			{
				for (i++; i < _text.size(); i++) {
					if (_text[i] == '\\') {
						i++;
					} else if (_text[i] == '"') {
						return i + 1;
					}
				}
				return NotFound;
			}

			// Returns the position after a value of any type
			std::size_t SkipValue(std::size_t i) const
			{
				if (i >= _text.size()) {
					return NotFound;
				}
				if (_text[i] == '"') {
					return SkipString(i);
				}
				if (_text[i] == '{' || _text[i] == '[') {
					std::int32_t depth = 0;
					while (i < _text.size()) {
						i = SkipBlank(i);
						if (i >= _text.size()) {
							break;
						}
						char c = _text[i];
						if (c == '"') {
							i = SkipString(i);
							if (i == NotFound) {
								return NotFound;
							}
							continue;
						}
						if (c == '{' || c == '[') {
							depth++;
						} else if (c == '}' || c == ']') {
							if (--depth == 0) {
								return i + 1;
							}
						}
						i++;
					}
					return NotFound;
				}

				std::size_t start = i;
				while (i < _text.size() && _text.find_first_of(",]}/ \t\r\n", i) != i) {
					i++;
				}
				return (i > start ? i : NotFound);
			}

			bool ScanContainer(std::size_t start, Container& container) const
			{
				bool isObject = (_text[start] == '{');
				container.Start = start;
				std::size_t i = SkipBlank(start + 1);
				while (i < _text.size()) {
					if (_text[i] == (isObject ? '}' : ']')) {
						container.End = i;
						return true;
					}

					Item item;
					item.Start = i;
					item.Comma = NotFound;
					if (isObject) {
						if (_text[i] != '"') {
							return false;
						}
						std::size_t keyEnd = SkipString(i);
						if (keyEnd == NotFound) {
							return false;
						}
						// The name may have escape sequences
						Json::Value key;
						if (!ParseText("[" + _text.substr(i, keyEnd - i) + "]", key)) {
							return false;
						}
						std::string_view keyView;
						if (key[0].get(keyView) != Json::SUCCESS) {
							return false;
						}
						item.Key = std::string(keyView);
						i = SkipBlank(keyEnd);
						if (i >= _text.size() || _text[i] != ':') {
							return false;
						}
						i = SkipBlank(i + 1);
					}
					item.ValueStart = i;
					item.ValueEnd = SkipValue(i);
					if (item.ValueEnd == NotFound) {
						return false;
					}
					i = SkipBlank(item.ValueEnd);
					if (i < _text.size() && _text[i] == ',') {
						item.Comma = i;
						i = SkipBlank(i + 1);
					}
					container.Items.push_back(std::move(item));
				}
				return false;
			}

			std::size_t GetLineStart(std::size_t position) const
			{
				while (position > 0 && _text[position - 1] != '\n') {
					position--;
				}
				return position;
			}

			std::string GetLineIndent(std::size_t position) const
			{
				std::size_t start = GetLineStart(position);
				std::size_t end = start;
				while (end < _text.size() && (_text[end] == ' ' || _text[end] == '\t')) {
					end++;
				}
				return _text.substr(start, end - start);
			}

			bool IsFirstOnLine(std::size_t position) const
			{
				std::size_t start = GetLineStart(position);
				return (start > 0 && start + GetLineIndent(position).size() == position);
			}

			SmallVector<std::string, 0> GetOrderedNames(const Json::Value& object) const
			{
				SmallVector<std::string, 0> names;
				for (const auto& name : object.getMemberNames()) {
					names.push_back(std::string(name.data(), name.size()));
				}
				auto getRank = [this](const std::string& name) {
					for (std::size_t i = 0; i < _keyOrder.size(); i++) {
						if (_keyOrder[i] == StringView(name.data(), name.size())) {
							return i;
						}
					}
					return _keyOrder.size();
				};
				std::stable_sort(names.begin(), names.end(), [&](const std::string& a, const std::string& b) {
					return (getRank(a) < getRank(b));
				});
				return names;
			}

			std::string Format(const Json::Value& value, const std::string& indent) const
			{
				if (value.isObject() && !value.empty()) {
					std::string result = "{";
					std::string itemIndent = indent + _indentUnit;
					bool first = true;
					for (const std::string& name : GetOrderedNames(value)) {
						result += (first ? "" : ",");
						result += _newLine + itemIndent + ToQuotedString(name) + ": " + Format(value[name.c_str()], itemIndent);
						first = false;
					}
					return result + _newLine + indent + "}";
				}
				if (value.isArray() && !value.empty()) {
					bool isSimple = true;
					for (const auto& item : value) {
						isSimple &= !(item.isObject() || item.isArray());
					}
					std::string result = "[";
					std::string itemIndent = indent + _indentUnit;
					bool first = true;
					for (const auto& item : value) {
						result += (first ? "" : ",");
						result += (isSimple ? " " : _newLine + itemIndent) + Format(item, itemIndent);
						first = false;
					}
					return result + (isSimple ? " " : _newLine + indent) + "]";
				}
				return ToCompactString(value);
			}

			void Replace(std::size_t start, std::size_t end, std::string text)
			{
				_edits.push_back(Edit { start, end, std::move(text) });
			}

			bool UpdateValue(const Item& item, const Json::Value& oldValue, const Json::Value& newValue)
			{
				if (oldValue == newValue) {
					return true;
				}
				if (oldValue.isObject() && newValue.isObject()) {
					return UpdateObject(item.ValueStart, oldValue, newValue);
				}
				if (oldValue.isArray() && newValue.isArray()) {
					return UpdateArray(item.ValueStart, oldValue, newValue);
				}
				Replace(item.ValueStart, item.ValueEnd, Format(newValue, GetLineIndent(item.Start)));
				return true;
			}

			// Removes an item with its comma, and with the whole line if nothing else is on it
			void RemoveItem(const Item& item)
			{
				std::size_t start = item.Start;
				std::size_t end = (item.Comma != NotFound ? item.Comma + 1 : item.ValueEnd);
				std::size_t next = end;
				while (next < _text.size() && (_text[next] == ' ' || _text[next] == '\t')) {
					next++;
				}
				bool isLast = (next < _text.size() && (_text[next] == '\r' || _text[next] == '\n'));
				if (isLast && IsFirstOnLine(start)) {
					start = GetLineStart(start);
					end = _text.find('\n', next) + 1;
				} else if (item.Comma != NotFound && !isLast) {
					end = next;
				}
				Replace(start, end, {});
			}

			// Adds items to the end of a container, and makes the commas right after some of its items were removed
			void FinishContainer(const Container& container, ArrayView<const bool> removed, ArrayView<const std::string> added)
			{
				const Item* lastKept = nullptr;
				for (std::size_t i = 0; i < container.Items.size(); i++) {
					if (!removed[i]) {
						lastKept = &container.Items[i];
					}
				}

				if (added.empty()) {
					bool lastWasRemoved = (!container.Items.empty() && lastKept != &container.Items.back());
					if (lastKept != nullptr && lastWasRemoved && container.Items.back().Comma == NotFound && lastKept->Comma != NotFound) {
						Replace(lastKept->Comma, lastKept->Comma + 1, {});
					}
					return;
				}

				if (lastKept != nullptr && lastKept->Comma == NotFound) {
					Replace(lastKept->ValueEnd, lastKept->ValueEnd, ",");
				}

				if (IsFirstOnLine(container.End)) {
					std::string indent = GetItemIndent(container);
					std::string text;
					for (std::size_t i = 0; i < added.size(); i++) {
						text += indent + added[i] + (i + 1 < added.size() ? "," : "") + _newLine;
					}
					std::size_t position = GetLineStart(container.End);
					Replace(position, position, std::move(text));
				} else {
					std::string text;
					bool isSpaced = (_text[container.End - 1] == ' ' || _text[container.End - 1] == '\t');
					for (std::size_t i = 0; i < added.size(); i++) {
						text += (i > 0 || !isSpaced ? " " : "") + added[i] + (i + 1 < added.size() ? "," : "");
					}
					Replace(container.End, container.End, text + " ");
				}
			}

			std::string GetItemIndent(const Container& container) const
			{
				if (!container.Items.empty() && IsFirstOnLine(container.Items[0].Start)) {
					return GetLineIndent(container.Items[0].Start);
				}
				return GetLineIndent(container.End) + _indentUnit;
			}

			// Replaces a container with nothing inside, not even a comment
			bool ReplaceEmpty(const Container& container, const Json::Value& newValue)
			{
				if (_text.find_first_not_of(" \t\r\n", container.Start + 1) != container.End) {
					return false;
				}
				Replace(container.Start, container.End + 1, Format(newValue, GetLineIndent(container.Start)));
				return true;
			}

			bool UpdateObject(std::size_t start, const Json::Value& oldValue, const Json::Value& newValue)
			{
				Container container;
				if (!ScanContainer(start, container)) {
					return false;
				}
				if (ReplaceEmpty(container, newValue)) {
					return true;
				}

				SmallVector<bool, 0> removed;
				for (std::size_t i = 0; i < container.Items.size(); i++) {
					const Item& item = container.Items[i];
					const char* name = item.Key.c_str();
					bool isRemoved = !newValue.isMember(name);
					removed.push_back(isRemoved);
					if (isRemoved) {
						RemoveItem(item);
						continue;
					}
					// The last one counts if a name is there more times
					bool isRepeated = false;
					for (std::size_t j = i + 1; j < container.Items.size(); j++) {
						isRepeated |= (container.Items[j].Key == item.Key);
					}
					if (!isRepeated && !UpdateValue(item, oldValue[name], newValue[name])) {
						return false;
					}
				}

				SmallVector<std::string, 0> added;
				std::string indent = GetItemIndent(container);
				for (const std::string& name : GetOrderedNames(newValue)) {
					if (!oldValue.isMember(name.c_str())) {
						added.push_back(ToQuotedString(name) + ": " + Format(newValue[name.c_str()], indent));
					}
				}
				FinishContainer(container, removed, added);
				return true;
			}

			bool UpdateArray(std::size_t start, const Json::Value& oldValue, const Json::Value& newValue)
			{
				Container container;
				if (!ScanContainer(start, container)) {
					return false;
				}
				if (ReplaceEmpty(container, newValue)) {
					return true;
				}
				std::size_t oldCount = oldValue.size(), newCount = newValue.size();
				if (container.Items.size() != oldCount) {
					return false;
				}

				// Items that are the same at the start and at the end stay untouched
				std::size_t sameStart = 0, sameEnd = 0;
				std::size_t shorter = std::min<std::size_t>(oldCount, newCount);
				while (sameStart < shorter && oldValue[Json::ArrayIndex(sameStart)] == newValue[Json::ArrayIndex(sameStart)]) {
					sameStart++;
				}
				while (sameEnd < shorter - sameStart &&
					oldValue[Json::ArrayIndex(oldCount - 1 - sameEnd)] == newValue[Json::ArrayIndex(newCount - 1 - sameEnd)]) {
					sameEnd++;
				}

				SmallVector<bool, 0> removed;
				for (std::size_t i = 0; i < oldCount; i++) {
					bool isRemoved = (i >= newCount - sameEnd && i < oldCount - sameEnd);
					removed.push_back(isRemoved);
					if (isRemoved) {
						RemoveItem(container.Items[i]);
					} else if (i >= sameStart && i < oldCount - sameEnd &&
						!UpdateValue(container.Items[i], oldValue[Json::ArrayIndex(i)], newValue[Json::ArrayIndex(i)])) {
						return false;
					}
				}

				SmallVector<std::string, 0> added;
				std::string indent = GetItemIndent(container);
				for (std::size_t i = oldCount - sameEnd; i < newCount - sameEnd; i++) {
					added.push_back(Format(newValue[Json::ArrayIndex(i)], indent));
				}
				if (sameEnd > 0 && !added.empty()) {
					const Item& next = container.Items[oldCount - sameEnd];
					std::string separator = (IsFirstOnLine(next.Start) ? _newLine + GetLineIndent(next.Start) : " ");
					std::string text;
					for (const std::string& item : added) {
						text += item + "," + separator;
					}
					Replace(next.Start, next.Start, std::move(text));
					added.clear();
				}
				FinishContainer(container, removed, added);
				return true;
			}
		};
	}

	bool JsonTextUpdater::Update(StringView text, const Json::Value& value, ArrayView<const StringView> keyOrder, String& result)
	{
		std::string oldText(text.data(), text.size());
		Json::Value oldValue;
		if (!ParseText(oldText, oldValue) || !oldValue.isObject() || !value.isObject()) {
			return false;
		}

		Json::Value newValue = Normalize(value);
		std::string newText;
		if (!Updater(oldText, keyOrder).Run(oldValue, newValue, newText)) {
			return false;
		}

		Json::Value check;
		if (!ParseText(newText, check) || !(check == newValue)) {
			LOGE("Changed JSON text doesn't hold the expected values");
			return false;
		}

		result = String(newText.data(), newText.size());
		return true;
	}
}

#endif
