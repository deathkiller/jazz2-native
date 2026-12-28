#include "IPanelPage.h"

#if defined(WITH_ADMIN_PANEL)

#include "../../Multiplayer/ServerAdministration.h"
#include "../../../nCine/Application.h"
#include "../../../nCine/Input/IInputManager.h"

#include <Containers/StringConcatenable.h>
#include <Core/I18n.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::UI::Administration
{
	namespace
	{
		class AdminsPage : public IPanelPage
		{
		public:
			explicit AdminsPage(IPanelContext& context)
				: _context(context), _list(nullptr)
			{
			}

			AdminPage GetPage() const override {
				return AdminPage::Admins;
			}

			StringView GetTitle() const override {
				// TRANSLATORS: Page of the administration panel
				return _x("admin", "Administrators");
			}

			void Create(Stack& content) override
			{
				_list = PanelParts::AddList(content);
				_list->RowHeight = PanelParts::TwoLineRowHeight;
				_list->EmptyText = _x("admin", "There are no admin groups, add one and give its password to those you trust");
				_list->CountFunc = [this]() { return std::int32_t(_items.size()); };
				_list->RowText = [this](std::int32_t index) { return (IsValid(index) ? _items[index].Key : String()); };
				_list->DrawRow = [this](Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover) { DrawRow(painter, index, row, picked, hover); };
				_list->OnSelectionChanged = [this](std::int32_t index) { _selectedKey = (IsValid(index) ? _items[index].Key : String()); };
				_list->OnActivated = [this](std::int32_t index) { Edit(index); };

				auto* buttons = content.Add<WrapStack>(Theme::Spacing);
				buttons->Add<Button>(_x("admin", "Add Group..."), StockIcon::Plus, [this]() { ShowGroupDialog(nullptr); });
				buttons->Add<Button>(_x("admin", "Add Player..."), StockIcon::Plus, [this]() { ShowPlayerDialog(nullptr); });
				auto* edit = buttons->Add<Button>(_x("admin", "Edit..."), StockIcon::None, [this]() { Edit(_list->GetSelected()); });
				edit->IsEnabledFunc = [this]() { return IsValid(_list->GetSelected()); };
				auto* password = buttons->Add<Button>(_x("admin", "New Password"), StockIcon::None, [this]() { ResetPassword(); });
				password->IsEnabledFunc = [this]() { return IsGroupSelected(); };
				auto* remove = buttons->Add<Button>(_x("admin", "Remove"), StockIcon::Delete, [this]() { Remove(); });
				remove->IsEnabledFunc = [this]() { return IsValid(_list->GetSelected()); };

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
				_items.assign(snapshot.Items.begin(), snapshot.Items.end());
				std::int32_t selected = -1;
				for (std::size_t i = 0; i < _items.size(); i++) {
					if (!_selectedKey.empty() && _items[i].Key == _selectedKey) {
						selected = std::int32_t(i);
						break;
					}
				}
				if (_list != nullptr) {
					_list->SetSelected(selected, false);
				}
			}

		private:
			IPanelContext& _context;
			SmallVector<AdminListItem, 0> _items;
			String _selectedKey;
			VirtualList* _list;

			bool IsValid(std::int32_t index) const {
				return (index >= 0 && index < std::int32_t(_items.size()));
			}

			bool IsGroupSelected() const {
				std::int32_t index = _list->GetSelected();
				return (IsValid(index) && _items[index].Type == AdminListItem::Kind::Group);
			}

			static StringView DescribeRight(AdminRights right)
			{
				switch (right) {
					// TRANSLATORS: What admins of a group are allowed to do
					case AdminRights::Spectate: return _x("admin", "Look around and zoom while spectating");
					case AdminRights::ViewPlayers: return _x("admin", "See the list of players");
					case AdminRights::Players: return _x("admin", "Kick, mute and message players");
					case AdminRights::Bans: return _x("admin", "Ban players, see their addresses");
					case AdminRights::Rounds: return _x("admin", "Change the level and the running round");
					case AdminRights::ViewConfig: return _x("admin", "See the configuration of the server");
					case AdminRights::Config: return _x("admin", "Change the configuration of the server");
					case AdminRights::Packs: return _x("admin", "Install level packs");
					default: return _x("admin", "Everything, also manage admins");
				}
			}

			static String DescribeGroup(StringView name)
			{
				// TRANSLATORS: Choice of rights of an admin, either the ones of a group or its own
				return String(name.empty() ? _x("admin", "Own rights") : name);
			}

			static void AddGroupEntry(SmallVectorImpl<MenuEntry>& entries, const std::shared_ptr<String>& group, const String& groupName)
			{
				MenuEntry entry;
				entry.Label = DescribeGroup(groupName);
				entry.Execute = [group, groupName]() { *group = groupName; };
				entry.IsChecked = [group, groupName]() { return (*group == groupName); };
				entries.push_back(Death::move(entry));
			}

			void Edit(std::int32_t index)
			{
				if (!IsValid(index)) {
					return;
				}
				if (_items[index].Type == AdminListItem::Kind::Group) {
					ShowGroupDialog(&_items[index]);
				} else {
					ShowPlayerDialog(&_items[index]);
				}
			}

			// Check boxes of all rights, they can't be used while a group is chosen instead
			static void AddRights(Stack& content, const std::shared_ptr<AdminRights>& rights, const std::shared_ptr<String>& group)
			{
				for (AdminRights right : { AdminRights::Spectate, AdminRights::ViewPlayers, AdminRights::Players, AdminRights::Bans, AdminRights::Rounds,
					AdminRights::ViewConfig, AdminRights::Config, AdminRights::Packs, AdminRights::All }) {
					auto* checkBox = content.Add<CheckBox>(DescribeRight(right),
						[rights, right]() { return HasAdminRights(*rights, right); },
						[rights, right](bool checked) {
							if (right == AdminRights::All) {
								*rights = (checked ? AdminRights::All : AdminRights::Players);
							} else {
								// Without any of the others it can't be everything anymore
								*rights = (checked ? *rights | right : AdminRights(std::uint32_t(*rights) & ~std::uint32_t(right | AdminRights::Admins)));
							}
						});
					if (right == AdminRights::Packs) {
						checkBox->Tooltip = _x("admin", "Level packs can contain scripts that run on the server, give it only to those you trust");
					}
					checkBox->IsEnabledFunc = [rights, group, right]() {
						// One that is included in another one can't be taken away
						bool isIncluded = ((right & AdminRights::ReadOnly) == right && HasAdminRights(*rights & ~right, right));
						return ((group == nullptr || group->empty()) && !isIncluded);
					};
				}
			}

			// Adds a group, or changes the item
			void ShowGroupDialog(const AdminListItem* item)
			{
				// TRANSLATORS: Titles of windows
				auto dialog = std::make_unique<Dialog>(item != nullptr ? _x("admin", "Admin Group") : _x("admin", "New Admin Group"), true);
				Dialog* dialogPtr = dialog.get();
				auto* form = dialog->GetContent()->Add<Form>();
				auto* name = form->AddRow(_x("admin", "Name"))->Add<TextBox>();
				name->Flex = 1.0f;
				name->MaxLength = 32;

				auto rights = std::make_shared<AdminRights>(AdminRights::Players);
				bool isNew = (item == nullptr);
				String previousName, previousRights;
				if (item != nullptr) {
					previousName = item->Key;
					previousRights = item->Text;
					name->Text = item->Key;
					TryParseAdminRights(item->Text, *rights);
				}
				AddRights(*dialog->GetContent(), rights, nullptr);

				dialog->AddButton(isNew ? _x("admin", "Add") : _x("admin", "Save"), [this, dialogPtr, name, rights, isNew, previousName, previousRights]() {
					String groupName = name->Text.trimmed();
					if (groupName.empty() || *rights == AdminRights::None) {
						return;
					}
					dialogPtr->Close();
					if (isNew) {
						_context.Execute(AdminAction(AdminActionType::AddGroup, groupName, AdminRightsToString(*rights)), {}, [this, groupName](StringView password) {
							ShowPassword(groupName, password);
						});
						return;
					}
					AdminEntryEdit edit;
					edit.Key = groupName;
					edit.Text = AdminRightsToString(*rights);
					edit.PreviousText = previousRights;
					_selectedKey = groupName;
					_context.Execute(AdminAction(AdminActionType::EditAdmin, previousName, edit.ToData(), 0, std::uint8_t(AdminListItem::Kind::Group)), _x("admin", "The changes were saved"));
				}, true);
				dialog->AddButton(_x("admin", "Cancel"), [dialogPtr]() { dialogPtr->Close(); });
				PanelParts::ShowModal(_context.GetSurface(), Death::move(dialog), name);
			}

			// Adds an admin listed by ID, or changes the item
			void ShowPlayerDialog(const AdminListItem* item)
			{
				bool isNew = (item == nullptr);
				// TRANSLATORS: Titles of windows, {} is name of a player or an ID
				auto dialog = std::make_unique<Dialog>(isNew ? String(_x("admin", "New Administrator")) : _fx("admin", "Rights of \"{}\"", item->Name.empty() ? item->Key : item->Name), true);
				Dialog* dialogPtr = dialog.get();
				auto* form = dialog->GetContent()->Add<Form>();
				TextBox* uniquePlayerId = nullptr;
				if (isNew) {
					uniquePlayerId = form->AddRow(_x("admin", "Player ID"))->Add<TextBox>();
					uniquePlayerId->Flex = 1.0f;
					uniquePlayerId->MaxLength = std::int32_t(AdminAction::MaxTargetLength);
				}

				// Name of the group the player is in, or empty with rights of its own
				auto group = std::make_shared<String>();
				auto rights = std::make_shared<AdminRights>(AdminRights::Players);
				SmallVector<String, 0> groups;
				for (const AdminListItem& other : _items) {
					if (other.Type == AdminListItem::Kind::Group) {
						groups.push_back(other.Key);
					}
				}
				String previousKey, previousRights;
				if (item != nullptr) {
					previousKey = item->Key;
					previousRights = item->Text;
					if (item->Text == "*"_s) {
						*rights = AdminRights::All;
					} else if (!TryParseAdminRights(item->Text, *rights)) {
						*rights = AdminRights::Players;
						*group = item->Text;
					}
				}
				auto* dropdown = form->AddRow(_x("admin", "Rights"))->Add<Dropdown>([group]() { return DescribeGroup(*group); }, [group, groups](SmallVectorImpl<MenuEntry>& entries) {
					AddGroupEntry(entries, group, {});
					for (const String& groupName : groups) {
						AddGroupEntry(entries, group, groupName);
					}
				});
				dropdown->Flex = 1.0f;
				AddRights(*dialog->GetContent(), rights, group);

				dialog->AddButton(isNew ? _x("admin", "Add") : _x("admin", "Save"), [this, dialogPtr, uniquePlayerId, group, rights, previousKey, previousRights]() {
					AdminEntryEdit edit;
					edit.Key = previousKey;
					if (uniquePlayerId != nullptr && !ServerAdministration::TryParsePlayerId(uniquePlayerId->Text.trimmed(), edit.Key)) {
						_context.GetSurface().ShowToast(_x("admin", "This isn't an ID of a player"), StockIcon::Warning);
						return;
					}
					if (group->empty() && *rights == AdminRights::None) {
						return;
					}
					edit.Text = (group->empty() ? AdminRightsToString(*rights) : *group);
					edit.PreviousText = previousRights;
					_selectedKey = edit.Key;
					dialogPtr->Close();
					_context.Execute(AdminAction(AdminActionType::EditAdmin, previousKey, edit.ToData(), 0, std::uint8_t(AdminListItem::Kind::Admin)), _x("admin", "The changes were saved"));
				}, true);
				dialog->AddButton(_x("admin", "Cancel"), [dialogPtr]() { dialogPtr->Close(); });
				PanelParts::ShowModal(_context.GetSurface(), Death::move(dialog), uniquePlayerId);
			}

			void ResetPassword()
			{
				if (!IsGroupSelected()) {
					return;
				}
				String groupName = _items[_list->GetSelected()].Key;
				// TRANSLATORS: Question in a window, {} is name of a group
				PanelParts::Confirm(_context.GetSurface(), _x("admin", "New Password"),
					_fx("admin", "Create a new password for \"{}\"?\nEverybody else who used the previous one will be logged out.", groupName), _x("admin", "Create"), [this, groupName]() {
						_context.Execute(AdminAction(AdminActionType::ResetGroupPassword, groupName), {}, [this, groupName](StringView password) {
							ShowPassword(groupName, password);
						});
					});
			}

			void Remove()
			{
				std::int32_t index = _list->GetSelected();
				if (!IsValid(index)) {
					return;
				}
				if (_items[index].Type != AdminListItem::Kind::Group) {
					const AdminListItem& item = _items[index];
					// TRANSLATORS: Question in a window, {} is name of a player or an ID
					PanelParts::Confirm(_context.GetSurface(), _x("admin", "Remove"), _fx("admin", "Take admin rights from \"{}\"?", item.Name.empty() ? item.Key : item.Name),
						_x("admin", "Remove"), [this, key = item.Key]() {
							_context.Execute(AdminAction(AdminActionType::RemoveAdmin, key), _x("admin", "The player isn't an admin anymore"));
						});
					return;
				}
				String groupName = _items[_list->GetSelected()].Key;
				// TRANSLATORS: Question in a window, {} is name of a group
				PanelParts::Confirm(_context.GetSurface(), _x("admin", "Remove"),
					_fx("admin", "Remove group \"{}\"?\nEverybody logged in with its password will be logged out and players listed in it won't be admins anymore.", groupName), _x("admin", "Remove"), [this, groupName]() {
						_context.Execute(AdminAction(AdminActionType::RemoveGroup, groupName), _x("admin", "The group was removed"));
					});
			}

			void ShowPassword(StringView groupName, StringView password)
			{
				// TRANSLATORS: Title of a window, {} is name of an admin group
				auto dialog = std::make_unique<Dialog>(_fx("admin", "Password of \"{}\"", groupName));
				Dialog* dialogPtr = dialog.get();
				dialog->GetContent()->Add<WrappedLabel>(_x("admin", "Write it down now, it won't be shown again. Admins type /admin in the console to log in."), Theme::Text);
				dialog->GetContent()->Add<TextBox>(password);
				dialog->AddButton(_x("admin", "Copy"), [this, value = String(password)]() {
					theApplication().GetInputManager().SetClipboardText(value);
					_context.GetSurface().ShowToast(_x("admin", "Copied"), StockIcon::Check);
				}, true);
				dialog->AddButton(_x("admin", "Close"), [dialogPtr]() { dialogPtr->Close(); });
				PanelParts::ShowModal(_context.GetSurface(), Death::move(dialog));
			}

			void DrawRow(Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover)
			{
				if (!IsValid(index)) {
					return;
				}
				const AdminListItem& item = _items[index];
				bool isGroup = (item.Type == AdminListItem::Kind::Group);
				Rectf upper, lower;
				PanelParts::DrawTwoLineRow(painter, row, picked, hover, upper, lower);
				painter.PushClip(row);
				// TRANSLATORS: Kinds of rows in the list of admins
				PanelParts::DrawRightText(painter, upper, isGroup ? _x("admin", "Group") : _x("admin", "Player"), Theme::TextDim);
				painter.PushClip(upper);
				painter.TextInRect(isGroup || item.Name.empty() ? item.Key : String(item.Name + " - "_s + item.Key), upper, isGroup ? Theme::TextAccent : Theme::Text);
				painter.PopClip();

				String details = (item.Text == "*"_s ? String(_x("admin", "All rights")) : item.Text);
				if (isGroup) {
					if (item.Value == 0) {
						details = String(details + " - "_s + _x("admin", "without a password"));
					} else if (!item.Name.empty()) {
						// TRANSLATORS: {} are names of players
						details = String(details + " - "_s + _fx("admin", "logged in: {}", item.Name));
					}
				}
				painter.TextInRect(details, lower, Theme::TextDim);
				painter.PopClip();
			}
		};
	}

	std::unique_ptr<IPanelPage> CreateAdminsPage(IPanelContext& context)
	{
		return std::make_unique<AdminsPage>(context);
	}
}

#endif
