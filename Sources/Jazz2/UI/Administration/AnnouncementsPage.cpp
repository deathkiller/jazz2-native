#include "OptionForm.h"

#if defined(WITH_ADMIN_PANEL)

#include "../../Multiplayer/AccessEntry.h"

#include <Containers/StringConcatenable.h>
#include <Core/I18n.h>
#include <Core/Json/JsonValue.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::UI::Administration
{
	namespace
	{
		constexpr std::int32_t DayCount = 7;

		class AnnouncementsPage : public IPanelPage
		{
		public:
			explicit AnnouncementsPage(IPanelContext& context)
				: _context(context), _version(0), _list(nullptr)
			{
			}

			AdminPage GetPage() const override {
				return AdminPage::Announcements;
			}

			StringView GetTitle() const override {
				// TRANSLATORS: Page of the administration panel with messages the server shows by itself
				return _x("admin", "Announcements");
			}

			void Create(Stack& content) override
			{
				PanelParts::AddIncludeNotice(_context, content);
				auto* notice = content.Add<WrappedLabel>(_x("admin", "There are too many announcements to be shown, they can be changed only in the configuration file"), Theme::TextWarning);
				notice->IsVisibleFunc = [this]() { return !_context.GetDraft().IsEditable(ServerConfigDraft::Announcements); };

				_list = PanelParts::AddList(content);
				_list->RowHeight = PanelParts::TwoLineRowHeight;
				_list->CountFunc = [this]() { UpdateItems(); return std::int32_t(_items.size()); };
				_list->RowText = [this](std::int32_t index) { return (IsValid(index) ? _items[index].Content.Message : String()); };
				_list->DrawRow = [this](Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover) { DrawRow(painter, index, row, picked, hover); };
				_list->OnActivated = [this](std::int32_t index) {
					if (PanelParts::CanChangeConfig(_context)) {
						ShowEditDialog(index);
					}
				};
				_list->EmptyText = _x("admin", "The server doesn't show any messages by itself");

				auto* planned = content.Add<WrappedLabel>(StringView(), Theme::TextDim);
				planned->TextFunc = [this]() { return DescribePlanned(); };
				planned->IsVisibleFunc = [this]() { return !DescribePlanned().empty(); };

				auto canChange = [this]() { return PanelParts::CanChangeConfig(_context); };
				auto* buttons = content.Add<WrapStack>(Theme::Spacing);
				auto* add = buttons->Add<Button>(_x("admin", "Add..."), StockIcon::Plus, [this]() { ShowEditDialog(-1); });
				add->IsEnabledFunc = [this]() { return _context.GetDraft().IsEditable(ServerConfigDraft::Announcements); };
				add->IsVisibleFunc = canChange;
				AddButton(*buttons, _x("admin", "Edit..."), StockIcon::None, [this](std::int32_t index) { ShowEditDialog(index); })->IsVisibleFunc = canChange;
				AddButton(*buttons, _x("admin", "Remove"), StockIcon::Delete, [this](std::int32_t index) { Remove(index); })->IsVisibleFunc = canChange;
				auto* show = AddButton(*buttons, _x("admin", "Show Now"), StockIcon::None, [this](std::int32_t index) {
					const Announcement& announcement = _items[index].Content;
					_context.Execute(AdminAction(AdminActionType::Announce, {}, announcement.Message, 0, announcement.IsAlert ? 1 : 0), _x("admin", "The message was shown"));
				});
				show->IsVisibleFunc = [this]() { return HasAdminRights(_context.GetClient().GetRights(), AdminRights::Players); };

				if (_context.GetClient().GetSnapshot().Page == GetPage()) {
					OnSnapshot(_context.GetClient().GetSnapshot());
				}
			}

			void OnLeave() override
			{
				_list = nullptr;
			}

			void OnSnapshot(const AdminSnapshot& snapshot) override
			{
				_planned.assign(snapshot.Announcements.begin(), snapshot.Announcements.end());
			}

		private:
			struct Item
			{
				Announcement Content;
				// As it's written in the configuration, one that isn't valid has to stay as it is
				JsonValue Source;
				bool IsUsed;
			};

			// What is edited in the window
			struct Edited
			{
				Announcement Item;
				// Which one it is, negative for a new one, somebody else can change the others meanwhile
				std::int32_t Index;
				JsonValue Source;
				bool IsRepeated;
				bool HasDate;
			};

			IPanelContext& _context;
			SmallVector<Item, 0> _items;
			SmallVector<AdminAnnouncement, 0> _planned;
			std::uint32_t _version;
			VirtualList* _list;

			void UpdateItems()
			{
				if (_version == _context.GetDraft().GetVersion()) {
					return;
				}
				_version = _context.GetDraft().GetVersion();
				_items.clear();
				const JsonValue& source = _context.GetDraft().GetValue(ServerConfigDraft::Announcements);
				if (source.IsArray()) {
					for (const JsonValue& value : source.GetElements()) {
						Item& item = _items.emplace_back();
						String error;
						item.IsUsed = Announcement::TryRead(value, item.Content, error);
						item.Source = value;
					}
				}
			}

			void SaveItems()
			{
				JsonValue target = JsonValue::MakeArray(_items.size());
				for (const Item& item : _items) {
					target.Append(item.Source);
				}
				_context.GetDraft().SetValue(ServerConfigDraft::Announcements, target);
			}

			bool IsValid(std::int32_t index) const {
				return (index >= 0 && index < std::int32_t(_items.size()));
			}

			Button* AddButton(Stack& buttons, StringView text, IconId icon, Function<void(std::int32_t)>&& onClick)
			{
				auto* button = buttons.Add<Button>(text, icon, [this, onClick = Death::move(onClick)]() mutable {
					std::int32_t index = _list->GetSelected();
					if (IsValid(index)) {
						onClick(index);
					}
				});
				button->IsEnabledFunc = [this]() { return IsValid(_list->GetSelected()); };
				return button;
			}

			void Remove(std::int32_t index)
			{
				_items.erase(&_items[index]);
				SaveItems();
				_list->SetSelected(std::min(index, std::int32_t(_items.size()) - 1));
			}

			static StringView GetDayName(std::int32_t day)
			{
				switch (day) {
					// TRANSLATORS: Abbreviations of days of the week
					case 0: return _x("admin", "Sun");
					case 1: return _x("admin", "Mon");
					case 2: return _x("admin", "Tue");
					case 3: return _x("admin", "Wed");
					case 4: return _x("admin", "Thu");
					case 5: return _x("admin", "Fri");
					default: return _x("admin", "Sat");
				}
			}

			static String DescribeTime(const Announcement& item)
			{
				if (item.Interval.GetTotalMilliseconds() > 0) {
					// TRANSLATORS: How often an announcement is shown, {} is time (e.g. "30m")
					return _fx("admin", "every {}", DurationToString(item.Interval));
				}
				String time = format("{}:{:.2}", item.MinuteOfDay / 60, item.MinuteOfDay % 60);
				if (item.Year != 0) {
					return format("{}-{:.2}-{:.2} {}", item.Year, item.Month, item.Day, time);
				}
				if (item.Days == 0) {
					// TRANSLATORS: When an announcement is shown, {} is time of day
					return _fx("admin", "every day at {}", time);
				}
				String days;
				for (std::int32_t i = 0; i < DayCount; i++) {
					// The week begins on Monday here
					std::int32_t day = (i + 1) % DayCount;
					if ((item.Days & (1 << day)) != 0) {
						days = (days.empty() ? String(GetDayName(day)) : String(days + ", "_s + GetDayName(day)));
					}
				}
				return String(days + " "_s + time);
			}

			String DescribePlanned() const
			{
				String result;
				for (const AdminAnnouncement& item : _planned) {
					if (item.IsOnce) {
						// TRANSLATORS: Message that is shown only once, first {} is time (e.g. "10m"), second {} is the message
						String text = _fx("admin", "In {}: {}", DurationToString(TimeSpan::FromSeconds(item.SecsLeft)), item.Message);
						result = (result.empty() ? text : String(result + "\n"_s + text));
					}
				}
				return result;
			}

			void DrawRow(Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover)
			{
				if (!IsValid(index)) {
					return;
				}
				const Announcement& item = _items[index].Content;
				Rectf upper, lower;
				PanelParts::DrawTwoLineRow(painter, row, picked, hover, upper, lower);
				painter.PushClip(row);
				painter.TextInRect(item.Message, upper, Theme::Text);
				if (!_items[index].IsUsed) {
					painter.TextInRect(_x("admin", "Something in it isn't valid, the server ignores it"), lower, Theme::TextWarning);
					painter.PopClip();
					return;
				}
				String details = DescribeTime(item);
				if (item.IsAlert) {
					details = String(details + " - "_s + _x("admin", "in the middle of the screen"));
				}
				for (const AdminAnnouncement& planned : _planned) {
					if (!planned.IsOnce && planned.Message == item.Message) {
						// TRANSLATORS: When an announcement is shown the next time, {} is time (e.g. "10m")
						details = String(details + " - "_s + _fx("admin", "next in {}", DurationToString(TimeSpan::FromSeconds(planned.SecsLeft))));
						break;
					}
				}
				painter.TextInRect(details, lower, Theme::TextDim);
				painter.PopClip();
			}

			static bool TryParseNumbers(StringView text, char separator, std::int32_t* numbers, std::int32_t count)
			{
				for (std::int32_t i = 0; i < count; i++) {
					auto parts = text.partition(separator);
					StringView part = parts[0].trimmed();
					if (part.empty() || part.size() > 4 || (i + 1 < count) == parts[1].empty()) {
						return false;
					}
					numbers[i] = 0;
					for (char c : part) {
						if (c < '0' || c > '9') {
							return false;
						}
						numbers[i] = numbers[i] * 10 + (c - '0');
					}
					text = parts[2];
				}
				return true;
			}

			void ShowEditDialog(std::int32_t index)
			{
				auto edited = std::make_shared<Edited>();
				if (IsValid(index)) {
					edited->Item = _items[index].Content;
					edited->Index = index;
					edited->Source = _items[index].Source;
				} else {
					edited->Index = -1;
					edited->Item.Interval = TimeSpan::FromSeconds(30 * 60);
				}
				edited->IsRepeated = (edited->Item.Interval.GetTotalMilliseconds() > 0);
				edited->HasDate = (edited->Item.Year != 0);
				if (!edited->IsRepeated) {
					edited->Item.Interval = TimeSpan::FromSeconds(30 * 60);
				}

				auto dialog = std::make_unique<Dialog>(edited->Index < 0 ? _x("admin", "New Announcement") : _x("admin", "Announcement"));
				Dialog* dialogPtr = dialog.get();
				auto* message = dialog->GetContent()->Add<TextBox>(edited->Item.Message);
				message->MaxLength = std::int32_t(Announcement::MaxMessageLength);
				message->Placeholder = _x("admin", "Message");
				// TRANSLATORS: Keep {ServerName} and {PlayerCount} as they are
				message->Tooltip = _x("admin", "{ServerName} and {PlayerCount} are replaced by what they are at that time");

				auto* form = dialog->GetContent()->Add<Form>();
				// TRANSLATORS: Label of when an announcement is shown
				auto* when = form->AddRow(_x("admin", "When"))->Add<Dropdown>([edited]() {
					return String(edited->IsRepeated ? _x("admin", "Again and again") : edited->HasDate ? _x("admin", "On a date") : _x("admin", "On days of the week"));
				}, [edited](SmallVectorImpl<MenuEntry>& entries) {
					for (std::int32_t i = 0; i < 3; i++) {
						MenuEntry entry;
						// TRANSLATORS: Choices of when an announcement is shown
						entry.Label = (i == 0 ? _x("admin", "Again and again") : i == 1 ? _x("admin", "On days of the week") : _x("admin", "On a date"));
						entry.Execute = [edited, i]() { edited->IsRepeated = (i == 0); edited->HasDate = (i == 2); };
						entry.IsChecked = [edited, i]() { return (edited->IsRepeated == (i == 0) && (edited->IsRepeated || edited->HasDate == (i == 2))); };
						entries.push_back(Death::move(entry));
					}
				});
				when->Flex = 1.0f;

				auto* intervalRow = form->AddRow(_x("admin", "Every"));
				intervalRow->GetParent()->IsVisibleFunc = [edited]() { return edited->IsRepeated; };
				// In minutes, half of a minute is the shortest one
				auto* interval = intervalRow->Add<NumberBox>([edited]() { return float(edited->Item.Interval.GetTotalSeconds()) / 60.0f; }, [edited](float value, bool) {
					edited->Item.Interval = TimeSpan::FromSeconds(std::max(std::int64_t(value * 60.0f + 0.5f), Announcement::MinIntervalSecs));
				}, 0.5f, 7.0f * 24.0f * 60.0f, 1.0f, 1);
				interval->Width = 60.0f;
				// TRANSLATORS: Unit after a number
				intervalRow->Add<Label>(_x("admin", "minutes"), Theme::TextDim);

				auto* timeRow = form->AddRow(_x("admin", "Time"));
				timeRow->GetParent()->IsVisibleFunc = [edited]() { return !edited->IsRepeated; };
				auto* time = timeRow->Add<TextBox>(edited->IsRepeated ? "18:00"_s : StringView(format("{}:{:.2}", edited->Item.MinuteOfDay / 60, edited->Item.MinuteOfDay % 60)));
				time->Width = 60.0f;
				time->MaxLength = 5;
				timeRow->Add<Label>(_x("admin", "in the time zone of the server"), Theme::TextDim);

				auto* daysRow = form->AddRow(_x("admin", "Days"));
				daysRow->GetParent()->IsVisibleFunc = [edited]() { return (!edited->IsRepeated && !edited->HasDate); };
				daysRow->GetParent()->Tooltip = _x("admin", "Every day if none is chosen");
				for (std::int32_t i = 0; i < DayCount; i++) {
					std::int32_t day = (i + 1) % DayCount;
					auto* button = daysRow->Add<Button>(GetDayName(day), StockIcon::None, [edited, day]() { edited->Item.Days ^= std::uint8_t(1 << day); });
					button->IsCheckedFunc = [edited, day]() { return ((edited->Item.Days & (1 << day)) != 0); };
				}

				auto* dateRow = form->AddRow(_x("admin", "Date"));
				dateRow->GetParent()->IsVisibleFunc = [edited]() { return (!edited->IsRepeated && edited->HasDate); };
				auto* date = dateRow->Add<TextBox>(edited->HasDate ? StringView(format("{}-{:.2}-{:.2}", edited->Item.Year, edited->Item.Month, edited->Item.Day)) : StringView());
				date->Width = 90.0f;
				date->MaxLength = 10;
				// TRANSLATORS: Format of a date as it has to be typed, year, month and day
				date->Placeholder = _x("admin", "YYYY-MM-DD");

				dialog->GetContent()->Add<CheckBox>(_x("admin", "In the middle of the screen, not in the chat"), [edited]() { return edited->Item.IsAlert; }, [edited](bool value) { edited->Item.IsAlert = value; });

				dialog->AddButton(_x("admin", "OK"), [this, dialogPtr, edited, message, time, date]() {
					Announcement item = edited->Item;
					item.Message = message->Text.trimmed();
					item.Year = item.Month = item.Day = 0;
					bool isValid = !item.Message.empty();
					if (edited->IsRepeated) {
						item.MinuteOfDay = 0;
						item.Days = 0;
					} else {
						item.Interval = TimeSpan();
						std::int32_t numbers[3];
						isValid &= (TryParseNumbers(time->Text, ':', numbers, 2) && numbers[0] < 24 && numbers[1] < 60);
						item.MinuteOfDay = (isValid ? numbers[0] * 60 + numbers[1] : 0);
						if (edited->HasDate) {
							item.Days = 0;
							isValid = (isValid && TryParseNumbers(date->Text, '-', numbers, 3));
							if (isValid) {
								item.Year = numbers[0];
								item.Month = numbers[1];
								item.Day = numbers[2];
							}
						}
					}
					// Read again the same way as from the file, so it's really used then
					JsonValue value;
					Announcement checkedItem;
					String error;
					if (isValid) {
						item.Write(value);
						isValid = Announcement::TryRead(value, checkedItem, error);
					}
					if (!isValid) {
						_context.GetSurface().ShowToast(item.Message.empty() ? _x("admin", "The message is empty") : _x("admin", "The time or the date isn't valid"), StockIcon::Warning);
						return;
					}
					UpdateItems();
					if (edited->Index >= 0) {
						std::int32_t index = (IsValid(edited->Index) && _items[edited->Index].Source == edited->Source ? edited->Index : -1);
						for (std::int32_t i = 0; i < std::int32_t(_items.size()) && index < 0; i++) {
							index = (_items[i].Source == edited->Source ? i : -1);
						}
						if (index < 0) {
							edited->Index = -1;
							_context.GetSurface().ShowToast(_x("admin", "Somebody else changed or removed it meanwhile, confirm it again to add it as a new one"), StockIcon::Warning);
							return;
						}
						_items[index].Source = value;
					} else {
						_items.push_back(Item{ item, value, true });
					}
					SaveItems();
					dialogPtr->Close();
				}, true);
				dialog->AddButton(_x("admin", "Cancel"), [dialogPtr]() { dialogPtr->Close(); });
				PanelParts::ShowModal(_context.GetSurface(), Death::move(dialog), message);
			}
		};
	}

	std::unique_ptr<IPanelPage> CreateAnnouncementsPage(IPanelContext& context)
	{
		return std::make_unique<AnnouncementsPage>(context);
	}
}

#endif
