#include "JsonEditor.h"
#include "JsonDocument.h"
#include "JsonWriter.h"
#include "../../Containers/SmallVector.h"
#include "../../Containers/StringConcatenable.h"

#include <algorithm>

namespace Death { namespace Json {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	using namespace Containers;
	using namespace Containers::Literals;

	namespace
	{
		constexpr std::size_t NotFound = std::size_t(-1);

		// Compares a value that was read back with the one that was written, some values can't be written as they are
		bool IsSame(const JsonValue& written, const JsonValue& value)
		{
			if (written.IsArray() && value.IsArray()) {
				ArrayView<const JsonValue> writtenItems = written.GetElements();
				ArrayView<const JsonValue> items = value.GetElements();
				if (writtenItems.size() != items.size()) {
					return false;
				}
				for (std::size_t i = 0; i < items.size(); i++) {
					if (!IsSame(writtenItems[i], items[i])) {
						return false;
					}
				}
				return true;
			}
			if (written.IsObject() && value.IsObject()) {
				// Only the last one counts if there are more members with the same name
				for (auto member : written.GetMembers()) {
					if (written.Find(member.Name) == &member.Value) {
						const JsonValue* other = value.Find(member.Name);
						if (other == nullptr || !IsSame(member.Value, *other)) {
							return false;
						}
					}
				}
				for (auto member : value.GetMembers()) {
					if (!written.Contains(member.Name)) {
						return false;
					}
				}
				return true;
			}
			return (written == value || written.ToString() == value.ToString());
		}

		// Finds differences between the text and the new value, the changes are applied all at once at the end
		class Updater
		{
		public:
			Updater(StringView text, ArrayView<const StringView> nameOrder)
				: _text(text), _nameOrder(nameOrder), _indentUnit("\t"_s)
			{
				StringView firstLineBreak = text.find('\n');
				_lineBreak = (firstLineBreak != nullptr && firstLineBreak.begin() != text.begin() && firstLineBreak.begin()[-1] == '\r' ? "\r\n"_s : "\n"_s);
			}

			void Run(JsonElement root, const JsonValue& oldValue, const JsonValue& newValue)
			{
				Container container = ScanContainer(root);
				if (!container.Items.empty() && IsFirstOnLine(container.Items[0].Start)) {
					StringView indent = GetLineIndent(container.Items[0].Start);
					StringView rootIndent = GetLineIndent(container.Start);
					if (indent.size() > rootIndent.size()) {
						_indentUnit = indent.exceptPrefix(rootIndent.size());
					}
				}
				UpdateContainer(root, oldValue, newValue, false);
			}

			String GetResult()
			{
				// A new text is always before a removed one at the same position
				std::stable_sort(_edits.begin(), _edits.end(), [](const Edit& a, const Edit& b) {
					return (a.Start != b.Start ? a.Start < b.Start : a.End < b.End);
				});

				std::size_t size = _text.size();
				for (const Edit& edit : _edits) {
					size = size - (edit.End - edit.Start) + edit.Text.size();
				}
				String result{NoInit, size};
				char* output = result.data();
				std::size_t position = 0;
				for (const Edit& edit : _edits) {
					DEATH_DEBUG_ASSERT(edit.Start >= position);
					std::memcpy(output, _text.data() + position, edit.Start - position);
					output += edit.Start - position;
					std::memcpy(output, edit.Text.data(), edit.Text.size());
					output += edit.Text.size();
					position = edit.End;
				}
				std::memcpy(output, _text.data() + position, _text.size() - position);
				return result;
			}

		private:
			struct Item {
				std::size_t Start;			// Of the name of a member, or of the value in an array
				std::size_t ValueStart;
				std::size_t ValueEnd;
				std::size_t Comma;			// The one after it, `NotFound` if there's none
			};

			struct Container {
				SmallVector<Item, 8> Items;
				std::size_t Start;
				std::size_t End;			// Position of the closing bracket
				bool IsSingleLine;
			};

			struct Edit {
				std::size_t Start;
				std::size_t End;
				String Text;
			};

			StringView _text;
			ArrayView<const StringView> _nameOrder;
			StringView _lineBreak;
			StringView _indentUnit;
			SmallVector<Edit, 8> _edits;

			void Replace(std::size_t start, std::size_t end, String text)
			{
				_edits.push_back(Edit{start, end, Death::move(text)});
			}

			// Skips white space, and also comments
			std::size_t SkipBlank(std::size_t i) const
			{
				while (i < _text.size()) {
					char c = _text[i];
					if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
						i++;
					} else if (c == '/') {
						i = SkipComment(i);
					} else {
						break;
					}
				}
				return i;
			}

			// The text is known to be valid, so there's always a comment after a slash
			std::size_t SkipComment(std::size_t i) const
			{
				StringView rest = _text.exceptPrefix(i + 2);
				if (_text[i + 1] == '/') {
					StringView end = rest.find('\n');
					return (end != nullptr ? std::size_t(end.begin() - _text.begin()) : _text.size());
				}
				StringView end = rest.find("*/"_s);
				return (end != nullptr ? std::size_t(end.end() - _text.begin()) : _text.size());
			}

			// Skips spaces and comments on the same line, returns `NotFound` if there's something else before the line break
			std::size_t SkipRestOfLine(std::size_t i) const
			{
				while (i < _text.size()) {
					char c = _text[i];
					if (c == ' ' || c == '\t') {
						i++;
					} else if (c == '/') {
						std::size_t end = SkipComment(i);
						if (_text[i + 1] == '*' && _text.slice(i, end).contains('\n')) {
							return NotFound;
						}
						// The line can end with CRLF, but it's not a part of the comment
						i = (end > i && _text[end - 1] == '\r' ? end - 1 : end);
					} else {
						return (c == '\r' || c == '\n' ? i : NotFound);
					}
				}
				return i;
			}

			std::size_t GetLineStart(std::size_t position) const
			{
				while (position > 0 && _text[position - 1] != '\n') {
					position--;
				}
				return position;
			}

			StringView GetLineIndent(std::size_t position) const
			{
				std::size_t start = GetLineStart(position);
				std::size_t end = start;
				while (end < _text.size() && (_text[end] == ' ' || _text[end] == '\t')) {
					end++;
				}
				return _text.slice(start, end);
			}

			bool IsFirstOnLine(std::size_t position) const
			{
				std::size_t start = GetLineStart(position);
				return (start > 0 && start + GetLineIndent(position).size() == position);
			}

			Container ScanContainer(JsonElement element) const
			{
				Container container;
				container.Start = std::size_t(element.GetPosition());
				container.End = container.Start + element.GetRawText().size() - 1;
				container.IsSingleLine = !element.GetRawText().contains('\n');

				std::size_t position = SkipBlank(container.Start + 1);
				auto addItem = [&](JsonElement value) {
					Item item;
					item.Start = position;
					item.ValueStart = std::size_t(value.GetPosition());
					item.ValueEnd = item.ValueStart + value.GetRawText().size();
					item.Comma = NotFound;
					position = SkipBlank(item.ValueEnd);
					if (_text[position] == ',') {
						item.Comma = position;
						position = SkipBlank(position + 1);
					}
					container.Items.push_back(item);
				};
				if (element.IsObject()) {
					for (JsonMember member : element.GetMembers()) {
						addItem(member.Value);
					}
				} else {
					for (const JsonElement& item : element.GetElements()) {
						addItem(item);
					}
				}
				return container;
			}

			StringView GetItemIndent(const Container& container, String& storage) const
			{
				if (!container.Items.empty() && IsFirstOnLine(container.Items[0].Start)) {
					return GetLineIndent(container.Items[0].Start);
				}
				storage = GetLineIndent(container.End) + _indentUnit;
				return storage;
			}

			std::size_t GetRank(StringView name) const
			{
				for (std::size_t i = 0; i < _nameOrder.size(); i++) {
					if (_nameOrder[i] == name) {
						return i;
					}
				}
				return _nameOrder.size();
			}

			void Write(JsonWriter& writer, const JsonValue& value, JsonLayout layout) const
			{
				if (value.IsObject()) {
					auto members = value.GetMembers();
					SmallVector<std::size_t, 16> order;
					for (std::size_t i = 0; i < members.size(); i++) {
						order.push_back(i);
					}
					std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
						return (GetRank(members[a].Name) < GetRank(members[b].Name));
					});
					writer.BeginObject(layout);
					for (std::size_t i : order) {
						writer.WriteName(members[i].Name);
						Write(writer, members[i].Value, layout);
					}
					writer.EndObject();
					return;
				}

				bool hasContainers = false;
				for (const JsonValue& item : value.GetElements()) {
					hasContainers |= (item.IsObject() || item.IsArray());
				}
				if (hasContainers || (value.IsArray() && layout == JsonLayout::SingleLine)) {
					writer.BeginArray(layout);
					for (const JsonValue& item : value.GetElements()) {
						Write(writer, item, layout);
					}
					writer.EndArray();
				} else {
					value.WriteTo(writer);
				}
			}

			// Returns text of a value, all lines but the first one are indented
			String Format(const JsonValue& value, StringView indent, bool isSingleLine) const
			{
				JsonWriter writer{JsonWriteFlags::Indented};
				writer.SetIndent(_indentUnit);
				writer.SetLineBreak(String{_lineBreak + indent});
				Write(writer, value, isSingleLine ? JsonLayout::SingleLine : JsonLayout::MultiLine);
				return Death::move(writer).ToString();
			}

			String FormatMember(StringView name, const JsonValue& value, StringView indent, bool isSingleLine) const
			{
				return JsonValue{name}.ToString() + ": "_s + Format(value, indent, isSingleLine);
			}

			void UpdateValue(const Item& item, JsonElement element, const JsonValue& oldValue, const JsonValue& newValue, bool isSingleLine)
			{
				if (oldValue == newValue) {
					return;
				}
				if ((oldValue.IsObject() && newValue.IsObject()) || (oldValue.IsArray() && newValue.IsArray())) {
					UpdateContainer(element, oldValue, newValue, isSingleLine);
				} else {
					Replace(item.ValueStart, item.ValueEnd, Format(newValue, GetLineIndent(item.Start), isSingleLine));
				}
			}

			void UpdateContainer(JsonElement element, const JsonValue& oldValue, const JsonValue& newValue, bool isParentSingleLine)
			{
				Container container = ScanContainer(element);
				StringView content = _text.slice(container.Start + 1, container.End);
				if (content.trimmed().empty()) {
					// There's nothing inside, not even a comment
					Replace(container.Start, container.End + 1, Format(newValue, GetLineIndent(container.Start), isParentSingleLine));
				} else if (oldValue.IsObject()) {
					UpdateObject(container, element, oldValue, newValue);
				} else {
					UpdateArray(container, element, oldValue, newValue);
				}
			}

			void UpdateObject(const Container& container, JsonElement element, const JsonValue& oldValue, const JsonValue& newValue)
			{
				// Members of the old value are in the same order as in the text
				SmallVector<bool, 32> removed;
				auto oldMembers = oldValue.GetMembers();
				std::size_t index = 0;
				for (JsonMember member : element.GetMembers()) {
					const Item& item = container.Items[index];
					const JsonValue& oldMemberValue = oldMembers[index].Value;
					index++;
					const JsonValue* value = newValue.Find(member.Name);
					removed.push_back(value == nullptr);
					if (value == nullptr) {
						RemoveItem(item);
					} else if (oldValue.Find(member.Name) == &oldMemberValue) {
						// The last one counts if there are more members with the same name
						UpdateValue(item, member.Value, oldMemberValue, *value, container.IsSingleLine);
					}
				}

				String storage;
				StringView indent = GetItemIndent(container, storage);
				auto members = newValue.GetMembers();
				SmallVector<std::size_t, 16> order;
				for (std::size_t i = 0; i < members.size(); i++) {
					if (!oldValue.Contains(members[i].Name)) {
						order.push_back(i);
					}
				}
				std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
					return (GetRank(members[a].Name) < GetRank(members[b].Name));
				});
				SmallVector<String, 0> added;
				for (std::size_t i : order) {
					added.push_back(FormatMember(members[i].Name, members[i].Value, indent, container.IsSingleLine));
				}
				FinishContainer(container, removed, added, indent);
			}

			void UpdateArray(const Container& container, JsonElement element, const JsonValue& oldValue, const JsonValue& newValue)
			{
				ArrayView<const JsonValue> oldItems = oldValue.GetElements();
				ArrayView<const JsonValue> newItems = newValue.GetElements();
				String storage;
				StringView indent = GetItemIndent(container, storage);

				SmallVector<JsonElement, 32> elements;
				for (const JsonElement& item : element.GetElements()) {
					elements.push_back(item);
				}

				// For each old item, index of the new one that is the same, so its text with all comments can be used
				SmallVector<std::size_t, 32> matches;
				FindMatches(oldItems, newItems, matches);

				SmallVector<bool, 32> removed;
				SmallVector<String, 0> added;
				std::size_t next = 0;			// The first new item that wasn't processed yet
				std::size_t anchor = NotFound;	// The last item that remains, new items are added after it
				std::size_t i = 0;
				while (i < oldItems.size()) {
					if (matches[i] != NotFound) {
						// Something was inserted before an item that stays
						while (next < matches[i]) {
							InsertAfter(container, anchor, Format(newItems[next++], indent, container.IsSingleLine), indent);
						}
						removed.push_back(false);
						anchor = i++;
						next++;
						continue;
					}

					// Items between two that stay are changed one by one, and the rest is removed or added
					std::size_t end = i;
					while (end < oldItems.size() && matches[end] == NotFound) {
						end++;
					}
					std::size_t newEnd = (end < oldItems.size() ? matches[end] : newItems.size());
					for (; i < end; i++) {
						if (next < newEnd) {
							UpdateValue(container.Items[i], elements[i], oldItems[i], newItems[next++], container.IsSingleLine);
							removed.push_back(false);
							anchor = i;
						} else {
							RemoveItem(container.Items[i]);
							removed.push_back(true);
						}
					}
				}
				while (next < newItems.size()) {
					added.push_back(Format(newItems[next++], indent, container.IsSingleLine));
				}
				FinishContainer(container, removed, added, indent);
			}

			static void FindMatches(ArrayView<const JsonValue> oldItems, ArrayView<const JsonValue> newItems, SmallVectorImpl<std::size_t>& matches)
			{
				matches.assign(oldItems.size(), NotFound);

				// Mostly only one item is different, so skip everything that is the same at the beginning and at the end
				std::size_t start = 0, oldEnd = oldItems.size(), newEnd = newItems.size();
				while (start < oldEnd && start < newEnd && oldItems[start] == newItems[start]) {
					matches[start] = start;
					start++;
				}
				while (oldEnd > start && newEnd > start && oldItems[oldEnd - 1] == newItems[newEnd - 1]) {
					oldEnd--;
					newEnd--;
					matches[oldEnd] = newEnd;
				}

				// Longest common subsequence of the rest, if it's not too expensive
#if defined(DEATH_TARGET_CONSTRAINED_MEMORY)
				constexpr std::size_t MaxTableSize = 4096;
#else
				constexpr std::size_t MaxTableSize = 262144;
#endif
				std::size_t height = oldEnd - start, width = newEnd - start;
				if (height == 0 || width == 0 || height > MaxTableSize / width) {
					return;
				}
				SmallVector<bool, 0> same;
				SmallVector<std::uint32_t, 0> lengths;
				same.resize(height * width);
				lengths.resize((height + 1) * (width + 1));
				for (std::size_t y = height; y > 0; y--) {
					for (std::size_t x = width; x > 0; x--) {
						bool isSame = (oldItems[start + y - 1] == newItems[start + x - 1]);
						same[(y - 1) * width + x - 1] = isSame;
						std::uint32_t* row = &lengths[(y - 1) * (width + 1)];
						row[x - 1] = (isSame ? row[width + 1 + x] + 1 : std::max<std::uint32_t>(row[width + 1 + x - 1], row[x]));
					}
				}
				std::size_t y = 0, x = 0;
				while (y < height && x < width) {
					const std::uint32_t* row = &lengths[y * (width + 1)];
					if (same[y * width + x]) {
						matches[start + y] = start + x;
						y++;
						x++;
					} else if (row[width + 1 + x] >= row[x + 1]) {
						y++;
					} else {
						x++;
					}
				}
			}

			// Removes an item with its comma, and with the whole line and a comment on it if there's nothing else
			void RemoveItem(const Item& item)
			{
				std::size_t start = item.Start;
				std::size_t end = (item.Comma != NotFound ? item.Comma + 1 : item.ValueEnd);
				std::size_t lineEnd = SkipRestOfLine(end);
				if (lineEnd != NotFound && lineEnd < _text.size() && IsFirstOnLine(start)) {
					start = GetLineStart(start);
					end = lineEnd + (_text[lineEnd] == '\r' && lineEnd + 1 < _text.size() && _text[lineEnd + 1] == '\n' ? 2 : 1);
				} else if (item.Comma != NotFound && lineEnd == NotFound) {
					while (_text[end] == ' ' || _text[end] == '\t') {
						end++;
					}
				}
				Replace(start, end, {});
			}

			// Inserts an item after another one that has a comma, or to the beginning of the container
			void InsertAfter(const Container& container, std::size_t anchor, StringView text, StringView indent)
			{
				std::size_t position = (anchor != NotFound ? container.Items[anchor].Comma : container.Start) + 1;
				std::size_t lineEnd = SkipRestOfLine(position);
				if (lineEnd != NotFound) {
					Replace(lineEnd, lineEnd, _lineBreak + indent + text + ","_s);
				} else if (anchor != NotFound) {
					Replace(position, position, " "_s + text + ","_s);
				} else {
					// Spaces after the bracket stay before the first item
					while (_text[position] == ' ' || _text[position] == '\t') {
						position++;
					}
					Replace(position, position, text + ", "_s);
				}
			}

			// Adds items to the end of a container, and makes the commas right after some of its items were removed
			void FinishContainer(const Container& container, ArrayView<const bool> removed, ArrayView<const String> added, StringView indent)
			{
				const Item* lastKept = nullptr;
				for (std::size_t i = 0; i < container.Items.size(); i++) {
					if (!removed[i]) {
						lastKept = &container.Items[i];
					}
				}

				if (added.empty()) {
					bool wasLastRemoved = (!container.Items.empty() && lastKept != &container.Items.back());
					if (lastKept != nullptr && wasLastRemoved && container.Items.back().Comma == NotFound) {
						Replace(lastKept->Comma, lastKept->Comma + 1, {});
					}
					return;
				}

				if (lastKept != nullptr && lastKept->Comma == NotFound) {
					Replace(lastKept->ValueEnd, lastKept->ValueEnd, ","_s);
				}

				String text;
				if (IsFirstOnLine(container.End)) {
					for (std::size_t i = 0; i < added.size(); i++) {
						text = text + indent + added[i] + (i + 1 < added.size() ? ","_s : ""_s) + _lineBreak;
					}
					std::size_t position = GetLineStart(container.End);
					Replace(position, position, Death::move(text));
				} else {
					bool hasSpace = (_text[container.End - 1] == ' ' || _text[container.End - 1] == '\t');
					for (std::size_t i = 0; i < added.size(); i++) {
						text = text + (i > 0 || !hasSpace ? " "_s : ""_s) + added[i] + (i + 1 < added.size() ? ","_s : ""_s);
					}
					Replace(container.End, container.End, text + " "_s);
				}
			}
		};
	}

	JsonEditor::JsonEditor()
		: _text("{\n}\n"_s), _value(JsonValue::MakeObject()), _isChanged(false)
	{
	}

	JsonEditor::~JsonEditor() = default;
	JsonEditor::JsonEditor(JsonEditor&&) noexcept = default;
	JsonEditor& JsonEditor::operator=(JsonEditor&&) noexcept = default;

	bool JsonEditor::Open(String text)
	{
		JsonDocument document;
		if (!document.Parse(StringView{text}, JsonReadFlags::Relaxed)) {
			_error = document.GetError();
			return false;
		}
		JsonElement root = document.GetRoot();
		if (!root.IsObject() && !root.IsArray()) {
			_error = {};
			_error.Code = JsonErrorCode::ValueExpected;
			return false;
		}
		_error = {};
		_value = JsonValue{root};
		_text = Death::move(text);
		_isChanged = false;
		return true;
	}

	bool JsonEditor::TryParseIndex(StringView text, std::size_t& index)
	{
		if (text.empty() || text.size() > 9) {
			return false;
		}
		index = 0;
		for (char c : text) {
			if (c < '0' || c > '9') {
				return false;
			}
			index = index * 10 + std::size_t(c - '0');
		}
		return true;
	}

	JsonValue* JsonEditor::FindValue(JsonValue& root, Path path)
	{
		JsonValue* value = &root;
		for (StringView part : path) {
			if (value->IsArray()) {
				std::size_t index;
				if (!TryParseIndex(part, index) || index >= value->Size()) {
					return nullptr;
				}
				value = &value->GetElements()[index];
			} else {
				value = value->Find(part);
				if (value == nullptr) {
					return nullptr;
				}
			}
		}
		return value;
	}

	bool JsonEditor::Set(Path path, JsonValue value)
	{
		if (path.empty()) {
			return Update(value);
		}

		JsonValue root = _value;
		JsonValue* parent = &root;
		for (StringView part : path.exceptSuffix(1)) {
			if (parent->IsArray()) {
				parent = FindValue(*parent, arrayView(&part, 1));
				if (parent == nullptr) {
					return false;
				}
			} else {
				parent = &parent->GetOrAdd(part);
				if (parent->IsNull()) {
					*parent = JsonValue::MakeObject();
				}
			}
			if (!parent->IsArray() && !parent->IsObject()) {
				return false;
			}
		}

		StringView name = path.back();
		if (parent->IsArray()) {
			std::size_t index;
			if (!TryParseIndex(name, index) || index > parent->Size()) {
				return false;
			}
			if (index == parent->Size()) {
				parent->Append(Death::move(value));
			} else {
				parent->GetElements()[index] = Death::move(value);
			}
		} else {
			parent->Set(name, Death::move(value));
		}
		return Update(root);
	}

	bool JsonEditor::Remove(Path path)
	{
		if (path.empty()) {
			return false;
		}

		JsonValue root = _value;
		JsonValue* parent = FindValue(root, path.exceptSuffix(1));
		if (parent == nullptr) {
			return false;
		}
		StringView name = path.back();
		if (parent->IsArray()) {
			std::size_t index;
			if (!TryParseIndex(name, index) || !parent->RemoveAt(index)) {
				return false;
			}
		} else if (!parent->Remove(name)) {
			return false;
		}
		return Update(root);
	}

	bool JsonEditor::Update(const JsonValue& value)
	{
		if (value.GetType() != _value.GetType()) {
			return false;
		}
		if (value == _value) {
			return true;
		}

		JsonDocument document;
		if (!document.Parse(StringView{_text}, JsonReadFlags::Relaxed | JsonReadFlags::KeepPositions)) {
			_error = document.GetError();
			return false;
		}
		Updater updater(_text, _nameOrder);
		updater.Run(document.GetRoot(), _value, value);
		String newText = updater.GetResult();

		// It's better to change nothing than to damage a file that someone edited by hand
		JsonValue written;
		if (!JsonValue::Parse(newText, written, JsonReadFlags::Relaxed, &_error)) {
			return false;
		}
		if (!IsSame(written, value)) {
			_error = {};
			_error.Code = JsonErrorCode::ExtraData;
			return false;
		}

		_error = {};
		_isChanged |= (newText != _text);
		_text = Death::move(newText);
		_value = Death::move(written);
		return true;
	}

}}
