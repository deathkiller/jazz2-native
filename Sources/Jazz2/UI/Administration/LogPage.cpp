#include "IPanelPage.h"

#if defined(WITH_ADMIN_PANEL)

#include "../../Multiplayer/AccessEntry.h"

#include "../../../nCine/Application.h"
#include "../../../nCine/Input/IInputManager.h"

#include <cmath>

#include <Containers/StringConcatenable.h>
#include <Core/I18n.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::UI::Administration
{
	namespace
	{
		class LogPage : public IPanelPage
		{
		public:
			explicit LogPage(IPanelContext& context)
				: _context(context), _hasData(false)
			{
			}

			AdminPage GetPage() const override {
				return AdminPage::Log;
			}

			StringView GetTitle() const override {
				// TRANSLATORS: Page of the administration panel with what admins did
				return _x("admin", "Log");
			}

			void Create(Stack& content) override
			{
				auto* search = content.Add<TextBox>(_filter);
				search->Placeholder = _x("admin", "Search");
				search->OnChanged = [this](StringView text) {
					_filter = text;
					Filter();
				};

				// The newest ones are at the top
				VirtualList* list = PanelParts::AddList(content);
				list->RowHeight = PanelParts::TwoLineRowHeight;
				list->CountFunc = [this, list]() {
					list->EmptyText = (!_hasData ? _x("admin", "Loading...") : _entries.empty() ? _x("admin", "Admins didn't do anything yet") : _x("admin", "Nothing was found"));
					return std::int32_t(_rows.size());
				};
				list->RowTooltip = [this](std::int32_t index) { return (GetEntry(index) != nullptr ? GetEntry(index)->Line : String()); };
				list->DrawRow = [this](Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover) { DrawRow(painter, index, row, picked, hover); };
				list->OnContextMenu = [this](std::int32_t index, Vector2f pos) {
					if (const Entry* entry = GetEntry(index)) {
						SmallVector<MenuEntry, 0> entries;
						MenuEntry& copy = entries.emplace_back();
						copy.Label = _x("admin", "Copy");
						copy.Execute = [line = entry->Line]() { theApplication().GetInputManager().SetClipboardText(line); };
						PopupMenu::Show(_context.GetSurface(), Death::move(entries), pos);
					}
				};

				if (_context.GetClient().GetSnapshot().Page == GetPage()) {
					OnSnapshot(_context.GetClient().GetSnapshot());
				}
			}

			void OnSnapshot(const AdminSnapshot& snapshot) override
			{
				_hasData = true;
				// The same log comes every second
				bool isSame = (_entries.size() == snapshot.LogLines.size() && (_entries.empty() ||
					(_entries.front().Line == snapshot.LogLines.back() && _entries.back().Line == snapshot.LogLines.front())));
				if (!isSame) {
					_entries.clear();
					for (std::size_t i = snapshot.LogLines.size(); i > 0; i--) {
						_entries.push_back(ParseLine(snapshot.LogLines[i - 1]));
					}
				}
				Filter();
			}

		private:
			struct Entry {
				String Line;				// As it's in the file
				String Admin;
				String Action;
				String Day;					// In the time zone of the player
				String Time;
				bool IsAgainstPlayer;
			};

			IPanelContext& _context;
			bool _hasData;
			SmallVector<Entry, 0> _entries;			// The newest one is the first
			SmallVector<std::int32_t, 0> _rows;		// Indices of entries, or -1 - index for the header of the day of the entry
			String _filter;

			const Entry* GetEntry(std::int32_t index) const {
				return (index >= 0 && index < std::int32_t(_rows.size()) && _rows[index] >= 0 ? &_entries[_rows[index]] : nullptr);
			}

			static String FormatDay(const DateTime::Tm& tm) {
				return format("{:.4}-{:.2}-{:.2}", tm.Year, tm.Month + 1, tm.Day);
			}

			static String FormatTime(const DateTime::Tm& tm) {
				return format("{:.2}:{:.2}", tm.Hour, tm.Minute);
			}

			static bool IsPlayerId(StringView text)
			{
				// Eight groups of four digits
				constexpr std::size_t IdLength = 39;
				if (text.size() != IdLength) {
					return false;
				}
				for (std::size_t i = 0; i < text.size(); i++) {
					char c = text[i];
					if ((i % 5) == 4 ? (c != ':') : !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) {
						return false;
					}
				}
				return true;
			}

			// Leaves out IDs that follow a name and converts times to the time zone of the player, the whole line is in the tooltip
			static String Simplify(StringView action)
			{
				constexpr std::size_t IdInBracketsLength = 41, TimeLength = 20;

				String result;
				std::size_t copied = 0;
				auto replace = [&](std::size_t from, std::size_t length, StringView by) {
					result = String(result + action.slice(copied, from) + by);
					copied = from + length;
				};
				for (std::size_t i = 0; i < action.size(); i++) {
					if (i < copied) {
						continue;
					}
					if (action[i] == ' ' && i + 1 + IdInBracketsLength <= action.size() && action[i + 1] == '(' && action[i + IdInBracketsLength] == ')' &&
						IsPlayerId(action.slice(i + 2, i + IdInBracketsLength))) {
						replace(i, 1 + IdInBracketsLength, {});
					} else if (action[i] == '2' && i + TimeLength <= action.size() && action[i + 10] == 'T' && action[i + TimeLength - 1] == 'Z') {
						DateTime time;
						if (TryParseTime(action.slice(i, i + TimeLength), time)) {
							auto tm = time.Partitioned();
							replace(i, TimeLength, String(FormatDay(tm) + " "_s + FormatTime(tm)));
						}
					}
				}
				result = String(result + action.exceptPrefix(copied));
				if (!result.empty() && result[0] >= 'a' && result[0] <= 'z') {
					result[0] = char(result[0] - 'a' + 'A');
				}
				return result;
			}

			// "<time> <admin> (<ID or console>) <action>", an admin can have spaces and brackets in the name
			static Entry ParseLine(StringView line)
			{
				Entry entry{};
				entry.Line = line;
				auto parts = line.partition(' ');
				DateTime time;
				StringView rest = line;
				if (TryParseTime(parts[0], time)) {
					auto tm = time.Partitioned();
					entry.Day = FormatDay(tm);
					entry.Time = FormatTime(tm);
					rest = parts[2];
				}
				for (std::size_t i = 0; i + 1 < rest.size(); i++) {
					if (rest[i] != ' ' || rest[i + 1] != '(') {
						continue;
					}
					StringView afterBracket = rest.exceptPrefix(i + 2);
					auto id = afterBracket.partition(')');
					if (id[0] == "console"_s || IsPlayerId(id[0])) {
						entry.Admin = rest.prefix(i);
						rest = id[2].trimmedPrefix();
						break;
					}
				}
				entry.Action = Simplify(rest);
				for (StringView word : { "banned"_s, "muted"_s, "kicked"_s, "killed"_s, "logged out"_s, "removed admin group"_s }) {
					entry.IsAgainstPlayer |= rest.hasPrefix(word);
				}
				return entry;
			}

			void Filter()
			{
				_rows.clear();
				StringView day;
				for (std::size_t i = 0; i < _entries.size(); i++) {
					const Entry& entry = _entries[i];
					if (!_filter.empty() && !PanelParts::MatchesFilter(entry.Line, _filter)) {
						continue;
					}
					if (entry.Day != day) {
						day = entry.Day;
						_rows.push_back(-1 - std::int32_t(i));
					}
					_rows.push_back(std::int32_t(i));
				}
			}

			static String DescribeDay(StringView day)
			{
				if (day == FormatDay(DateTime::UtcNow().Partitioned())) {
					// TRANSLATORS: Headers in the log of admins
					return _x("admin", "Today");
				}
				if (day == FormatDay((DateTime::UtcNow() - TimeSpan::FromDays(1)).Partitioned())) {
					return _x("admin", "Yesterday");
				}
				return day;
			}

			void DrawRow(Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover)
			{
				if (index < 0 || index >= std::int32_t(_rows.size())) {
					return;
				}
				float padding = painter.Px(Theme::Padding);
				if (_rows[index] < 0) {
					// At the bottom of its row, next to what it's about
					float height = painter.Px(Theme::RowHeight);
					float line = std::max(1.0f, std::round(painter.Px(1.0f)));
					painter.TextInRect(DescribeDay(_entries[-1 - _rows[index]].Day), Rectf(row.X + padding, row.Y + row.H - height - padding, row.W - padding * 2.0f, height), Theme::TextAccent);
					painter.FillRect(Rectf(row.X + padding, row.Y + row.H - line * 2.0f, row.W - padding * 2.0f, line), Theme::PanelBorderDim);
					return;
				}

				const Entry& entry = _entries[_rows[index]];
				Rectf upper, lower;
				PanelParts::DrawTwoLineRow(painter, row, picked, hover, upper, lower);
				painter.PushClip(row);
				// Times are below each other, everything else is next to them
				float timeWidth = std::ceil(painter.MeasureText("00:00"_s)) + padding * 3.0f;
				painter.TextInRect(entry.Time, upper, Theme::TextDim);
				Rectf action(upper.X + timeWidth, upper.Y, std::max(upper.W - timeWidth, 0.0f), upper.H);
				painter.PushClip(action);
				painter.TextInRect(entry.Action, action, entry.IsAgainstPlayer ? Theme::TextWarning : Theme::Text);
				painter.PopClip();
				painter.TextInRect(entry.Admin, Rectf(lower.X + timeWidth, lower.Y, std::max(lower.W - timeWidth, 0.0f), lower.H), Theme::TextDim);
				painter.PopClip();
			}
		};
	}

	std::unique_ptr<IPanelPage> CreateLogPage(IPanelContext& context)
	{
		return std::make_unique<LogPage>(context);
	}
}

#endif
