#include "IPanelPage.h"

#if defined(WITH_ADMIN_PANEL)

#include "../../Multiplayer/AccessEntry.h"
#include "../../Multiplayer/ServerAdministration.h"

#include <Containers/StringConcatenable.h>
#include <Core/I18n.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::UI::Administration
{
	namespace
	{
		class BansPage : public IPanelPage
		{
		public:
			explicit BansPage(IPanelContext& context)
				: _context(context), _tab(Tab::Bans), _list(nullptr)
			{
			}

			AdminPage GetPage() const override {
				return AdminPage::Bans;
			}

			StringView GetTitle() const override {
				// TRANSLATORS: Page of the administration panel
				return _x("admin", "Bans");
			}

			void Create(Stack& content) override
			{
				auto* tabs = content.Add<WrapStack>(Theme::Spacing);
				for (Tab tab : { Tab::Bans, Tab::Mutes, Tab::Whitelist }) {
					auto* button = tabs->Add<Button>(GetTabTitle(tab), StockIcon::None, [this, tab]() {
						_tab = tab;
						_selectedKey = {};
						Filter();
					});
					button->IsCheckedFunc = [this, tab]() { return (_tab == tab); };
				}

				auto* search = content.Add<TextBox>(_filter);
				search->Placeholder = _x("admin", "Search");
				search->OnChanged = [this](StringView text) {
					_filter = text;
					Filter();
				};

				_list = PanelParts::AddList(content);
				_list->RowHeight = PanelParts::TwoLineRowHeight;
				_list->CountFunc = [this]() { return std::int32_t(_items.size()); };
				_list->RowText = [this](std::int32_t index) { return (IsValid(index) ? (_items[index].Name.empty() ? _items[index].Key : _items[index].Name) : String()); };
				_list->DrawRow = [this](Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover) { DrawRow(painter, index, row, picked, hover); };
				_list->OnSelectionChanged = [this](std::int32_t index) { _selectedKey = (IsValid(index) ? _items[index].Key : String()); };
				_list->OnActivated = [this](std::int32_t index) { Edit(index); };

				auto* buttons = content.Add<WrapStack>(Theme::Spacing);
				buttons->Add<Button>(_x("admin", "Add..."), StockIcon::Plus, [this]() { ShowDialog(nullptr); });
				auto* edit = buttons->Add<Button>(_x("admin", "Edit..."), StockIcon::None, [this]() { Edit(_list->GetSelected()); });
				edit->IsEnabledFunc = [this]() { return IsValid(_list->GetSelected()); };
				auto* remove = buttons->Add<Button>(_x("admin", "Remove"), StockIcon::Delete, [this]() { Remove(); });
				remove->IsEnabledFunc = [this]() { return IsValid(_list->GetSelected()); };
				Filter();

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
				_all.assign(snapshot.Items.begin(), snapshot.Items.end());
				Filter();
			}

		private:
			enum class Tab
			{
				Bans,
				Mutes,
				Whitelist
			};

			IPanelContext& _context;
			Tab _tab;
			SmallVector<AdminListItem, 0> _all;
			SmallVector<AdminListItem, 0> _items;
			String _filter;
			String _selectedKey;
			VirtualList* _list;

			static StringView GetTabTitle(Tab tab)
			{
				switch (tab) {
					// TRANSLATORS: Lists of players on a page of the administration panel
					case Tab::Bans: return _x("admin", "Bans");
					case Tab::Mutes: return _x("admin", "Mutes");
					default: return _x("admin", "Whitelist");
				}
			}

			static Tab GetTab(AdminListItem::Kind kind)
			{
				switch (kind) {
					case AdminListItem::Kind::MutedPlayer: return Tab::Mutes;
					case AdminListItem::Kind::Whitelisted: return Tab::Whitelist;
					default: return Tab::Bans;
				}
			}

			bool IsValid(std::int32_t index) const {
				return (index >= 0 && index < std::int32_t(_items.size()));
			}

			void Filter()
			{
				_items.clear();
				std::int32_t selected = -1;
				bool isEmpty = true;
				for (const AdminListItem& item : _all) {
					if (GetTab(item.Type) != _tab) {
						continue;
					}
					isEmpty = false;
					if (!_filter.empty() && !PanelParts::MatchesFilter(String(item.Key + " "_s + item.Name + " "_s + item.Text + " "_s + item.By), _filter)) {
						continue;
					}
					if (!_selectedKey.empty() && item.Key == _selectedKey) {
						selected = std::int32_t(_items.size());
					}
					_items.push_back(item);
				}
				if (_list == nullptr) {
					return;
				}
				_list->SetSelected(selected, false);
				if (!isEmpty) {
					_list->EmptyText = _x("admin", "Nothing was found");
				} else if (_tab == Tab::Bans) {
					_list->EmptyText = _x("admin", "Nobody is banned");
				} else if (_tab == Tab::Mutes) {
					_list->EmptyText = _x("admin", "Nobody is muted");
				} else {
					_list->EmptyText = _x("admin", "The whitelist is empty, anybody can join");
				}
			}

			void Remove()
			{
				std::int32_t index = _list->GetSelected();
				if (!IsValid(index)) {
					return;
				}
				const AdminListItem& item = _items[index];
				AdminActionType type;
				StringView message;
				switch (_tab) {
					case Tab::Bans: type = AdminActionType::Unban; message = _x("admin", "The ban was removed"); break;
					case Tab::Mutes: type = AdminActionType::Unmute; message = _x("admin", "The player can write messages again"); break;
					default: type = AdminActionType::RemoveFromWhitelist; message = _x("admin", "The player was removed from the whitelist"); break;
				}
				// TRANSLATORS: Question in a window, {} is name of a player, an ID or an address
				PanelParts::Confirm(_context.GetSurface(), GetTabTitle(_tab), _fx("admin", "Remove \"{}\" from the list?", item.Name.empty() ? item.Key : item.Name),
					_x("admin", "Remove"), [this, type, key = item.Key, message]() {
						_context.Execute(AdminAction(type, key), message);
					});
			}

			void Edit(std::int32_t index)
			{
				if (IsValid(index)) {
					ShowDialog(&_items[index]);
				}
			}

			// Adds an entry, or changes the item
			void ShowDialog(const AdminListItem* item)
			{
				Tab tab = _tab;
				auto dialog = std::make_unique<Dialog>(GetTabTitle(tab));
				Dialog* dialogPtr = dialog.get();
				if (tab == Tab::Whitelist && item == nullptr) {
					bool isEmpty = true;
					for (const AdminListItem& item : _all) {
						if (item.Type == AdminListItem::Kind::Whitelisted) {
							isEmpty = false;
							break;
						}
					}
					if (isEmpty) {
						dialog->GetContent()->Add<WrappedLabel>(_x("admin", "Once somebody is on the whitelist, only players on it can join."), Theme::TextWarning);
					}
				}

				auto* form = dialog->GetContent()->Add<Form>();
				// TRANSLATORS: Label of what is banned, an ID of a player, or an address
				auto* target = form->AddRow(tab == Tab::Bans ? _x("admin", "ID or address") : _x("admin", "Player ID"))->Add<TextBox>();
				target->Flex = 1.0f;
				target->MaxLength = std::int32_t(AdminAction::MaxTargetLength);
				if (tab == Tab::Bans) {
					// TRANSLATORS: Hint in an empty box, keep the addresses as they are
					target->Placeholder = _x("admin", "Also a range, e.g. 203.0.113.0/24");
				}
				TextBox* name = nullptr;
				if (item != nullptr) {
					target->Text = item->Key;
					if (tab != Tab::Whitelist) {
						// TRANSLATORS: Label of the name of a banned or muted player
						name = form->AddRow(_x("admin", "Player name"))->Add<TextBox>(item->Name);
						name->Flex = 1.0f;
						name->MaxLength = std::int32_t(AdminAction::MaxTextLength);
					}
				}
				auto durationSecs = std::make_shared<std::int64_t>(item != nullptr ? AdminEntryEdit::KeepDuration : 0);
				if (tab != Tab::Whitelist) {
					PanelParts::AddDuration(*form, durationSecs, tab == Tab::Mutes, item != nullptr ? item->SecsLeft : 0);
				}
				auto* reason = form->AddRow(tab == Tab::Whitelist ? _x("admin", "Comment") : _x("admin", "Reason"))->Add<TextBox>();
				reason->Flex = 1.0f;
				reason->MaxLength = std::int32_t(AdminAction::MaxTextLength);
				if (item != nullptr) {
					reason->Text = item->Text;
				}
				auto edited = std::make_shared<AdminListItem>(item != nullptr ? *item : AdminListItem());
				bool isNew = (item == nullptr);

				dialog->AddButton(isNew ? _x("admin", "Add") : _x("admin", "Save"), [this, tab, dialogPtr, target, name, reason, durationSecs, edited, isNew]() {
					String key = target->Text.trimmed();
					if (key.empty()) {
						return;
					}
					String uniquePlayerId;
					bool isPlayerId = ServerAdministration::TryParsePlayerId(key, uniquePlayerId);
					AddressRange range;
					if (!isPlayerId && (tab != Tab::Bans || !AddressRange::TryParse(key, range))) {
						// Checked also by the server, but the window stays open here
						_context.GetSurface().ShowToast(tab == Tab::Bans ? _x("admin", "This isn't an ID, nor an address or a range") : _x("admin", "This isn't an ID of a player"),
							StockIcon::Warning);
						return;
					}
					String text = reason->Text.trimmed();
					std::int64_t secs = *durationSecs;
					if (!isNew) {
						AdminEntryEdit edit;
						edit.Key = (isPlayerId ? uniquePlayerId : key);
						edit.Name = (name != nullptr ? String(StringView(name->Text).trimmed()) : String());
						edit.Text = text;
						edit.DurationSecs = secs;
						edit.PreviousName = edited->Name;
						edit.PreviousText = edited->Text;
						_selectedKey = edit.Key;
						dialogPtr->Close();
						_context.Execute(AdminAction(AdminActionType::EditAccess, edited->Key, edit.ToData(), 0, std::uint8_t(edited->Type)), _x("admin", "The changes were saved"));
						return;
					}
					dialogPtr->Close();
					switch (tab) {
						case Tab::Bans:
							_context.Execute(AdminAction(isPlayerId ? AdminActionType::BanPlayer : AdminActionType::BanAddress, key, text, secs), _x("admin", "The ban was added"));
							break;
						case Tab::Mutes:
							_context.Execute(AdminAction(AdminActionType::Mute, uniquePlayerId, text, secs), _x("admin", "The player was muted"));
							break;
						default:
							_context.Execute(AdminAction(AdminActionType::AddToWhitelist, uniquePlayerId, text), _x("admin", "The player was added to the whitelist"));
							break;
					}
				}, true);
				dialog->AddButton(_x("admin", "Cancel"), [dialogPtr]() { dialogPtr->Close(); });
				PanelParts::ShowModal(_context.GetSurface(), Death::move(dialog), item != nullptr ? reason : target);
			}

			void DrawRow(Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover)
			{
				if (!IsValid(index)) {
					return;
				}
				const AdminListItem& item = _items[index];
				Rectf upper, lower;
				PanelParts::DrawTwoLineRow(painter, row, picked, hover, upper, lower);
				painter.PushClip(row);
				if (item.SecsLeft != 0) {
					// TRANSLATORS: How long a ban or a mute still lasts, {} is time (e.g. "1d 5h")
					PanelParts::DrawRightText(painter, upper, _fx("admin", "{} left", DurationToString(TimeSpan::FromSeconds(item.SecsLeft))), Theme::TextDim);
				}
				painter.PushClip(upper);
				painter.TextInRect(item.Name.empty() ? item.Key : String(item.Name + " - "_s + item.Key), upper,
					item.Type == AdminListItem::Kind::InvalidAddress ? Theme::TextDanger : Theme::Text);
				painter.PopClip();
				String details = item.Text;
				if (item.Type == AdminListItem::Kind::InvalidAddress) {
					details = _x("admin", "This isn't a valid address, nobody is banned by it");
				} else if (!item.By.empty()) {
					// TRANSLATORS: Who added a ban or a mute, {} is name of the admin
					String by = _fx("admin", "by {}", item.By);
					details = (details.empty() ? by : String(details + " - "_s + by));
				}
				painter.TextInRect(details, lower, Theme::TextDim);
				painter.PopClip();
			}
		};
	}

	std::unique_ptr<IPanelPage> CreateBansPage(IPanelContext& context)
	{
		return std::make_unique<BansPage>(context);
	}
}

#endif
