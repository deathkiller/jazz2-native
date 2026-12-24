#include "OptionForm.h"

#if defined(WITH_ADMIN_PANEL)

#include "../../Multiplayer/PlaylistPresets.h"
#include "../../Utils/JsonFile.h"
#include "../../../nCine/Input/InputEvents.h"

#include <Containers/StringConcatenable.h>
#include <Containers/StringStlView.h>
#include <Core/I18n.h>

#include <jsoncpp/json.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::UI::Administration
{
	namespace
	{
		class PlaylistPage : public IPanelPage
		{
		public:
			explicit PlaylistPage(IPanelContext& context)
				: _context(context), _entries(Json::arrayValue), _entriesVersion(0), _hasPreviousMarked(false), _showsAll(false), _anchor(-1), _list(nullptr)
			{
			}

			AdminPage GetPage() const override {
				return AdminPage::Playlist;
			}

			StringView GetTitle() const override {
				// TRANSLATORS: Page of the administration panel
				return _x("admin", "Playlist");
			}

			void Create(Stack& content) override
			{
				PanelParts::AddIncludeNotice(_context, content);
				auto* notice = content.Add<WrappedLabel>(_x("admin", "The playlist is too long to be shown, it can be changed only in the configuration file"), Theme::TextWarning);
				notice->IsVisibleFunc = [this]() { return !_context.GetDraft().IsEditable(ServerConfigDraft::Playlist); };

				auto* top = content.Add<Stack>(Orientation::Horizontal, Theme::Spacing);
				auto* presets = top->Add<Dropdown>([]() { return String(_x("admin", "Saved playlists")); }, [this](SmallVectorImpl<MenuEntry>& entries) { FillPresetMenu(entries); });
				presets->Width = 110.0f;
				top->Add<Stack>()->Flex = 1.0f;
				top->Add<CheckBox>(_x("admin", "Random order"), [this]() {
					bool isRandom = false;
					_context.GetDraft().GetValue("RandomizePlaylist"_s).get(isRandom);
					return isRandom;
				}, [this](bool isRandom) { _context.GetDraft().SetValue("RandomizePlaylist"_s, Json::Value(isRandom)); });

				_list = PanelParts::AddList(content);
				_list->RowHeight = PanelParts::TwoLineRowHeight;
				_list->CountFunc = [this]() { UpdateEntries(); return std::int32_t(_entries.size()); };
				_list->RowText = [this](std::int32_t index) { return GetLevelName(index); };
				_list->DrawRow = [this](Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover) { DrawRow(painter, index, row, picked, hover); };
				_list->OnRowPressed = [this](std::int32_t index, Vector2f, const PointerEvent& event) { Mark(index, event.Modifiers); };
				_list->OnSelectionChanged = [this](std::int32_t index) {
					// Rows picked with Ctrl or Shift are handled in Mark(), which is called after this
					_previousMarked = _marked;
					_hasPreviousMarked = true;
					_marked.clear();
				};
				_list->OnActivated = [this](std::int32_t) { ShowEditDialog(); };
				_list->OnContextMenu = [this](std::int32_t index, Vector2f pos) {
					if (_hasPreviousMarked && IsMarkedBefore(index)) {
						_marked = _previousMarked;
					}
					_hasPreviousMarked = false;
					ShowMenu(pos);
				};
				_list->EmptyText = _x("admin", "The playlist is empty");

				auto* buttons = content.Add<WrapStack>(Theme::Spacing);
				buttons->Add<Button>(_x("admin", "Add..."), StockIcon::Plus, [this]() { ShowAddDialog(); });
				AddButton(*buttons, _x("admin", "Edit..."), StockIcon::None, [this]() { ShowEditDialog(); });
				AddButton(*buttons, _x("admin", "Remove"), StockIcon::Delete, [this]() { Remove(); });
				auto* up = AddButton(*buttons, StringView(), StockIcon::ArrowUp, [this]() { Move(-1); });
				up->Tooltip = _x("admin", "Move up");
				auto* down = AddButton(*buttons, StringView(), StockIcon::ArrowDown, [this]() { Move(1); });
				down->Tooltip = _x("admin", "Move down");
				auto* more = buttons->Add<Button>(_x("admin", "More"), StockIcon::ChevronDown);
				more->OnClick = [this, more]() { ShowMenu(Vector2f(more->Bounds.X, more->Bounds.Y + more->Bounds.H)); };

				// Titles, and which levels aren't there
				_context.GetLevels();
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
				_round = snapshot.Round;
				_presets.assign(snapshot.Presets.begin(), snapshot.Presets.end());
				if (!_waitingPackId.empty() && _context.GetDraft().GetRevision() != 0) {
					String packId = Death::move(_waitingPackId);
					_waitingPackId = {};
					ShowAddDialog(packId);
				}
			}

			void AddLevelsOfPack(StringView packId) override
			{
				if (_context.GetDraft().GetRevision() != 0) {
					ShowAddDialog(packId);
				} else {
					// The playlist isn't known until the page has its data
					_waitingPackId = packId;
				}
			}

		private:
			IPanelContext& _context;
			Json::Value _entries;				// Of the draft, see UpdateEntries()
			SmallVector<bool, 0> _areValid;		// Whether the server uses everything in them
			std::uint32_t _entriesVersion;
			AdminRound _round;
			SmallVector<AdminPreset, 0> _presets;
			String _waitingPackId;				// See AddLevelsOfPack()
			SmallVector<std::int32_t, 0> _marked;	// Picked together with the selected row
			SmallVector<std::int32_t, 0> _previousMarked;	// Before the selected row changed
			bool _hasPreviousMarked;
			bool _showsAll;
			std::int32_t _anchor;
			VirtualList* _list;

			// What is edited in the window, the playlist can be replaced meanwhile
			struct Edited
			{
				SmallVector<std::int32_t, 0> Indices;
				SmallVector<Json::Value, 0> Entries;
				std::uint32_t Version;
				bool IsThere;
			};

			void UpdateEntries()
			{
				if (_entriesVersion != _context.GetDraft().GetVersion()) {
					_entriesVersion = _context.GetDraft().GetVersion();
					const Json::Value& playlist = _context.GetDraft().GetValue(ServerConfigDraft::Playlist);
					_entries = (playlist.isArray() ? playlist : Json::Value(Json::arrayValue));
					_areValid.clear();
					for (const Json::Value& entry : _entries) {
						_areValid.push_back(ServerConfigChange::IsItemValid(ServerConfigDraft::Playlist, entry));
					}
				}
			}

			void SetEntries(const Json::Value& entries)
			{
				if (!_context.GetDraft().IsEditable(ServerConfigDraft::Playlist)) {
					_context.GetSurface().ShowToast(_x("admin", "This isn't possible right now"), StockIcon::Warning);
					return;
				}
				_context.GetDraft().SetValue(ServerConfigDraft::Playlist, entries);
				UpdateEntries();
			}

			// Remembers how the edited entries look now
			void KeepEdited(Edited& edited) const
			{
				edited.Entries.clear();
				for (std::int32_t index : edited.Indices) {
					edited.Entries.push_back(GetEntry(index));
				}
				edited.Version = _entriesVersion;
			}

			// Whether the edited entries are still where they were
			bool IsStillThere(Edited& edited)
			{
				UpdateEntries();
				if (edited.IsThere && edited.Version != _entriesVersion) {
					edited.Version = _entriesVersion;
					for (std::size_t i = 0; i < edited.Indices.size() && edited.IsThere; i++) {
						edited.IsThere = (IsValid(edited.Indices[i]) && GetEntry(edited.Indices[i]) == edited.Entries[i]);
					}
				}
				return edited.IsThere;
			}

			bool IsValid(std::int32_t index) const {
				return (index >= 0 && index < std::int32_t(_entries.size()));
			}

			const Json::Value& GetEntry(std::int32_t index) const {
				return _entries[Json::ArrayIndex(index)];
			}

			String GetLevelName(std::int32_t index) const
			{
				std::string_view name;
				return (IsValid(index) && GetEntry(index)["LevelName"].get(name) == Json::SUCCESS ? String(StringView(name)) : String());
			}

			MpGameMode GetGameMode(const Json::Value& entry) const
			{
				Json::Value value;
				_context.GetDraft().GetEntryValue(entry, *ServerOption::Find("GameMode"_s), value);
				std::string_view name;
				return (value.get(name) == Json::SUCCESS ? ServerOption::NameToGameMode(name) : MpGameMode::Unknown);
			}

			bool IsMarkedBefore(std::int32_t index) const
			{
				for (std::int32_t marked : _previousMarked) {
					if (marked == index) {
						return true;
					}
				}
				return false;
			}

			// Rows the buttons work with, sorted
			void GetSelected(SmallVectorImpl<std::int32_t>& indices) const
			{
				indices.clear();
				for (std::int32_t i = 0; i < std::int32_t(_entries.size()); i++) {
					bool isSelected = (_list != nullptr && _list->GetSelected() == i);
					for (std::int32_t marked : _marked) {
						isSelected |= (marked == i);
					}
					if (isSelected) {
						indices.push_back(i);
					}
				}
			}

			void Mark(std::int32_t index, std::int32_t modifiers)
			{
				bool hadPreviousMarked = _hasPreviousMarked;
				_hasPreviousMarked = false;
				if ((modifiers & std::int32_t(KeyMod::Ctrl)) != 0) {
					if (hadPreviousMarked) {
						_marked = _previousMarked;
					}
					bool wasMarked = false;
					for (std::size_t i = 0; i < _marked.size(); i++) {
						if (_marked[i] == index) {
							_marked.erase(&_marked[i]);
							wasMarked = true;
							break;
						}
					}
					if (!wasMarked) {
						_marked.push_back(index);
					} else if (!_marked.empty()) {
						SmallVector<std::int32_t, 0> marked = _marked;
						_list->SetSelected(_marked.back(), false);
						_marked = marked;
						_hasPreviousMarked = false;
					}
				} else if ((modifiers & std::int32_t(KeyMod::Shift)) != 0 && _anchor >= 0) {
					_marked.clear();
					for (std::int32_t i = std::min(_anchor, index); i <= std::max(_anchor, index); i++) {
						_marked.push_back(i);
					}
					return;
				} else {
					_marked.clear();
					_marked.push_back(index);
				}
				_anchor = index;
			}

			Button* AddButton(Stack& buttons, StringView text, IconId icon, Function<void()>&& onClick)
			{
				auto* button = buttons.Add<Button>(text, icon, Death::move(onClick));
				button->IsEnabledFunc = [this]() { return IsValid(_list->GetSelected()); };
				return button;
			}

			void Remove()
			{
				SmallVector<std::int32_t, 0> selected;
				GetSelected(selected);
				if (selected.empty()) {
					return;
				}
				Json::Value entries(Json::arrayValue);
				for (std::int32_t i = 0; i < std::int32_t(_entries.size()); i++) {
					bool isRemoved = false;
					for (std::int32_t index : selected) {
						isRemoved |= (index == i);
					}
					if (!isRemoved) {
						entries.append(GetEntry(i));
					}
				}
				std::int32_t next = std::min(selected[0], std::int32_t(entries.size()) - 1);
				SetEntries(entries);
				_marked.clear();
				_list->SetSelected(next);
			}

			void Move(std::int32_t direction)
			{
				SmallVector<std::int32_t, 0> selected;
				GetSelected(selected);
				if (selected.empty() || (direction < 0 ? selected[0] == 0 : selected.back() + 1 == std::int32_t(_entries.size()))) {
					return;
				}
				Json::Value entries = _entries;
				for (std::size_t i = 0; i < selected.size(); i++) {
					std::int32_t index = selected[direction < 0 ? i : selected.size() - 1 - i];
					entries[Json::ArrayIndex(index)].swap(entries[Json::ArrayIndex(index + direction)]);
				}
				std::int32_t current = _list->GetSelected() + direction;
				SetEntries(entries);
				_list->SetSelected(current);
				_marked.clear();
				for (std::int32_t index : selected) {
					_marked.push_back(index + direction);
				}
			}

			void Duplicate()
			{
				SmallVector<std::int32_t, 0> selected;
				GetSelected(selected);
				if (selected.empty()) {
					return;
				}
				Json::Value entries(Json::arrayValue);
				std::int32_t last = selected.back();
				for (std::int32_t i = 0; i < std::int32_t(_entries.size()); i++) {
					entries.append(GetEntry(i));
					if (i == last) {
						for (std::int32_t index : selected) {
							entries.append(GetEntry(index));
						}
					}
				}
				SetEntries(entries);
				_marked.clear();
				_list->SetSelected(last + 1);
			}

			void ShowAddDialog(StringView packId = {})
			{
				PanelParts::ShowLevelPicker(_context, true, [this](ArrayView<const String> levels, MpGameMode gameMode) {
					UpdateEntries();
					Json::Value entries(Json::arrayValue);
					std::int32_t selected = (_list != nullptr ? _list->GetSelected() : -1);
					std::int32_t position = (IsValid(selected) ? selected + 1 : std::int32_t(_entries.size()));
					for (std::int32_t i = 0; i <= std::int32_t(_entries.size()); i++) {
						if (i == position) {
							for (const String& level : levels) {
								Json::Value entry(Json::objectValue);
								entry["LevelName"] = std::string(level.data(), level.size());
								if (gameMode != MpGameMode::Unknown) {
									StringView name = ServerOption::GameModeToName(gameMode);
									entry["GameMode"] = std::string(name.data(), name.size());
								}
								entries.append(entry);
							}
						}
						if (i < std::int32_t(_entries.size())) {
							entries.append(GetEntry(i));
						}
					}
					SetEntries(entries);
					_marked.clear();
					if (_list != nullptr) {
						_list->SetSelected(position);
					}
				}, true, packId);
			}

			void ShowEditDialog()
			{
				auto edited = std::make_shared<Edited>();
				GetSelected(edited->Indices);
				if (edited->Indices.empty()) {
					return;
				}
				edited->IsThere = true;
				KeepEdited(*edited);

				// TRANSLATORS: Titles of a window, {} is number of entries of the playlist
				auto dialog = std::make_unique<Dialog>(edited->Indices.size() == 1 ? _fx("admin", "Round {}", edited->Indices[0] + 1) : _fx("admin", "{} rounds", std::uint32_t(edited->Indices.size())));
				Dialog* dialogPtr = dialog.get();
				dialog->MaxScreenHeightFraction = 0.9f;
				Stack* content = dialog->GetContent();

				auto isThere = [this, edited]() { return IsStillThere(*edited); };
				auto change = [this, edited, isThere](Function<void(Json::Value&)>&& function) {
					if (isThere()) {
						Json::Value entries = _entries;
						for (std::int32_t index : edited->Indices) {
							function(entries[Json::ArrayIndex(index)]);
						}
						SetEntries(entries);
						KeepEdited(*edited);
					}
				};

				auto* notice = content->Add<WrappedLabel>(_x("admin", "Somebody else changed the playlist meanwhile, close this window and choose the round again"), Theme::TextWarning);
				notice->IsVisibleFunc = [isThere]() { return !isThere(); };
				if (edited->Indices.size() == 1) {
					auto* form = content->Add<Form>();
					form->IsVisibleFunc = isThere;
					auto* row = form->AddRow(_x("admin", "Level"));
					auto* level = row->Add<Label>();
					level->Flex = 1.0f;
					level->TextFunc = [this, edited]() { return GetLevelName(edited->Indices[0]); };
					row->Add<Button>(_x("admin", "Change..."), StockIcon::None, [this, edited, change]() {
						PanelParts::ShowLevelPicker(_context, false, [change](ArrayView<const String> levels, MpGameMode gameMode) {
							if (!levels.empty()) {
								change([&levels](Json::Value& entry) { entry["LevelName"] = std::string(levels[0].data(), levels[0].size()); });
							}
						}, false, {}, GetLevelName(edited->Indices[0]));
					});
				}
				auto* top = content->Add<Stack>(Orientation::Horizontal, Theme::Spacing);
				top->IsVisibleFunc = isThere;
				auto* hint = top->Add<Label>(_x("admin", "What isn't set here is taken from the options of the server"), Theme::TextDim);
				hint->Flex = 1.0f;
				top->Add<CheckBox>(_x("admin", "Show all"), [this]() { return _showsAll; }, [this](bool value) { _showsAll = value; });

				auto* scroll = content->Add<ScrollView>();
				scroll->Flex = 1.0f;
				scroll->IsVisibleFunc = isThere;
				auto* list = scroll->SetContent<Stack>(Orientation::Vertical, Theme::Spacing);

				auto source = std::make_shared<OptionForm::Source>();
				source->IsRoundOnly = true;
				source->GetValue = [this, edited, isThere](const ServerOption& option, Json::Value& value) {
					if (isThere()) {
						_context.GetDraft().GetEntryValue(GetEntry(edited->Indices[0]), option, value);
					}
				};
				source->SetValue = [change](const ServerOption& option, const Json::Value& value) {
					change([&](Json::Value& entry) { entry[std::string(option.Name.data(), option.Name.size())] = value; });
				};
				auto reset = [change](const ServerOption& option) {
					change([&](Json::Value& entry) { entry.removeMember(std::string(option.Name.data(), option.Name.size())); });
				};
				source->ResetValue = reset;
				source->UnsetValue = reset;
				source->CanUnset = [this, edited, isThere](const ServerOption& option) {
					Json::Value inherited;
					if (isThere()) {
						_context.GetDraft().GetEntryInheritedValue(GetEntry(edited->Indices[0]), option, inherited);
					}
					return inherited.isNull();
				};
				source->IsOwn = [this, edited, isThere](const ServerOption& option) {
					if (isThere()) {
						for (std::int32_t index : edited->Indices) {
							if (GetEntry(index).isMember(std::string_view(option.Name))) {
								return true;
							}
						}
					}
					return false;
				};
				source->GetNote = [this, edited, isThere](const ServerOption& option) {
					if (isThere() && edited->Indices.size() > 1) {
						Json::Value first, other;
						_context.GetDraft().GetEntryValue(GetEntry(edited->Indices[0]), option, first);
						for (std::size_t i = 1; i < edited->Indices.size(); i++) {
							_context.GetDraft().GetEntryValue(GetEntry(edited->Indices[i]), option, other);
							if (first != other) {
								// TRANSLATORS: Several rounds are edited at once and each has another value of the option
								return String(_x("admin", "not the same"));
							}
						}
					}
					return String();
				};
				source->IsVisible = [this, edited, isThere](const ServerOption& option) {
					if (_showsAll || !isThere()) {
						return true;
					}
					for (std::int32_t index : edited->Indices) {
						if (option.IsUsedBy(GetGameMode(GetEntry(index))) || GetEntry(index).isMember(std::string_view(option.Name))) {
							return true;
						}
					}
					return false;
				};
				source->ResetTooltip = _x("admin", "Use the value of the server");
				OptionForm::Create(_context, *list, source);

				dialog->AddButton(_x("admin", "Close"), [dialogPtr]() { dialogPtr->Close(); }, true);
				PanelParts::ShowModal(_context.GetSurface(), Death::move(dialog));
				dialogPtr->MaxStretchedWidth = 420.0f;
			}

			void ShowMenu(Vector2f pos)
			{
				std::int32_t index = _list->GetSelected();
				bool isValid = IsValid(index);
				bool canPlay = (isValid && HasAdminRights(_context.GetClient().GetRights(), AdminRights::Rounds));
				SmallVector<MenuEntry, 0> entries;
				auto add = [&entries](StringView label, bool isEnabled, Function<void()>&& execute) {
					MenuEntry& entry = entries.emplace_back();
					entry.Label = label;
					entry.Execute = Death::move(execute);
					entry.IsEnabled = [isEnabled]() { return isEnabled; };
				};
				// TRANSLATORS: Items in the menu of an entry of the playlist
				add(_x("admin", "Play Now"), canPlay, [this, index]() { Play(index); });
				add(_x("admin", "Edit..."), isValid, [this]() { ShowEditDialog(); });
				add(_x("admin", "Duplicate"), isValid, [this]() { Duplicate(); });
				add(_x("admin", "Remove"), isValid, [this]() { Remove(); });
				entries.push_back(MenuEntry::Separator());
				add(_x("admin", "Select All"), _entries.size() != 0, [this]() {
					_marked.clear();
					for (std::int32_t i = 0; i < std::int32_t(_entries.size()); i++) {
						_marked.push_back(i);
					}
					if (_list->GetSelected() < 0) {
						SmallVector<std::int32_t, 0> marked = _marked;
						_list->SetSelected(0);
						_marked = marked;
					}
				});
				PopupMenu::Show(_context.GetSurface(), Death::move(entries), pos);
			}

			void Play(std::int32_t index)
			{
				if (!IsValid(index)) {
					return;
				}
				if (_context.GetDraft().IsChanged(ServerConfigDraft::Playlist)) {
					_context.GetSurface().ShowToast(_x("admin", "Apply the changes of the playlist first"), StockIcon::Warning);
					return;
				}
				_context.Execute(AdminAction(AdminActionType::PlayEntry, format("{}", index), GetLevelName(index)), _x("admin", "The round begins"));
			}

			void FillPresetMenu(SmallVectorImpl<MenuEntry>& entries)
			{
				for (const AdminPreset& preset : _presets) {
					MenuEntry entry;
					// TRANSLATORS: Saved playlist, {} are its name and number of its rounds
					entry.Label = _fx("admin", "{} ({})", preset.Name, preset.EntryCount);
					entry.Submenu = [this, name = preset.Name, isIncluded = preset.IsIncluded](SmallVectorImpl<MenuEntry>& subentries) {
						auto add = [&subentries, isIncluded](StringView label, bool changesFile, Function<void()>&& execute) {
							MenuEntry& subentry = subentries.emplace_back();
							subentry.Label = label;
							subentry.Execute = Death::move(execute);
							// The configuration includes the file, so it's changed only by hand
							subentry.IsEnabled = [isEnabled = !(changesFile && isIncluded)]() { return isEnabled; };
						};
						// TRANSLATORS: What can be done with a saved playlist
						add(_x("admin", "Use Instead of This One"), false, [this, name]() { LoadPreset(name, false); });
						add(_x("admin", "Add to the End"), false, [this, name]() { LoadPreset(name, true); });
						subentries.push_back(MenuEntry::Separator());
						add(_x("admin", "Rename..."), true, [this, name]() { ShowNameDialog(_x("admin", "Rename"), name, [this, name](StringView newName) {
							_context.Execute(AdminAction(AdminActionType::RenamePreset, name, newName), _x("admin", "The playlist was renamed"));
						}); });
						add(_x("admin", "Remove"), true, [this, name]() {
							// TRANSLATORS: Question in a window, {} is name of a saved playlist
							PanelParts::Confirm(_context.GetSurface(), _x("admin", "Remove"), _fx("admin", "Remove the saved playlist \"{}\"?", name), _x("admin", "Remove"), [this, name]() {
								_context.Execute(AdminAction(AdminActionType::RemovePreset, name), _x("admin", "The playlist was removed"));
							});
						});
					};
					entries.push_back(Death::move(entry));
				}
				if (!entries.empty()) {
					entries.push_back(MenuEntry::Separator());
				}
				MenuEntry save;
				save.Label = _x("admin", "Save This One As...");
				save.Execute = [this]() { ShowNameDialog(_x("admin", "Save Playlist"), {}, [this](StringView name) { SavePreset(name); }); };
				save.IsEnabled = [this]() { return !_entries.empty(); };
				entries.push_back(Death::move(save));
			}

			void LoadPreset(StringView name, bool adds)
			{
				_context.Execute(AdminAction(AdminActionType::GetPreset, name), {}, [this, adds](StringView text) {
					Json::Value content;
					if (!Utils::JsonFile::Parse(text, content) || !content["Playlist"].isArray()) {
						return;
					}
					UpdateEntries();
					Json::Value entries = (adds ? _entries : Json::Value(Json::arrayValue));
					for (const Json::Value& entry : content["Playlist"]) {
						entries.append(entry);
					}
					SetEntries(entries);
					if (!adds && content["RandomizePlaylist"].isBool()) {
						_context.GetDraft().SetValue("RandomizePlaylist"_s, content["RandomizePlaylist"]);
					}
					_marked.clear();
				});
			}

			void SavePreset(StringView name)
			{
				bool exists = false;
				for (const AdminPreset& preset : _presets) {
					exists |= (preset.Name == name);
				}
				auto save = [this, name = String(name), exists]() {
					Json::Value content(Json::objectValue);
					content["Playlist"] = _entries;
					content["RandomizePlaylist"] = _context.GetDraft().GetValue("RandomizePlaylist"_s);
					std::string text = Utils::JsonFile::ToString(content, true);
					_context.Execute(AdminAction(AdminActionType::SavePreset, name, StringView(text.data(), text.size()), 0, exists ? 1 : 0), _x("admin", "The playlist was saved"));
				};
				if (exists) {
					PanelParts::Confirm(_context.GetSurface(), _x("admin", "Save Playlist"), _fx("admin", "Replace the saved playlist \"{}\"?", name), _x("admin", "Replace"), save);
				} else {
					save();
				}
			}

			void ShowNameDialog(StringView title, StringView name, Function<void(StringView)>&& callback)
			{
				auto dialog = std::make_unique<Dialog>(title);
				Dialog* dialogPtr = dialog.get();
				auto* textBox = dialog->GetContent()->Add<TextBox>(name);
				textBox->MaxLength = std::int32_t(PlaylistPresets::MaxNameLength);
				textBox->Placeholder = _x("admin", "Name");
				dialog->AddButton(_x("admin", "OK"), [this, dialogPtr, textBox, callback = Death::move(callback)]() mutable {
					String text = textBox->Text.trimmed();
					if (!PlaylistPresets::IsValidName(text)) {
						_context.GetSurface().ShowToast(_x("admin", "This name can't be used"), StockIcon::Warning);
						return;
					}
					// The window and the callback with it are gone after it's closed
					auto function = Death::move(callback);
					dialogPtr->Close();
					function(text);
				}, true);
				dialog->AddButton(_x("admin", "Cancel"), [dialogPtr]() { dialogPtr->Close(); });
				PanelParts::ShowModal(_context.GetSurface(), Death::move(dialog), textBox);
			}

			void DrawRow(Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover)
			{
				if (!IsValid(index)) {
					return;
				}
				for (std::int32_t marked : _marked) {
					picked |= (marked == index);
				}
				const Json::Value& entry = GetEntry(index);
				String levelName = GetLevelName(index);
				const AdminLevel* level = PanelParts::FindLevel(_context, levelName);
				bool isMissing = (level == nullptr && PanelParts::IsLevelMissing(_context, levelName));
				// Only of the playlist as it's saved, positions in a changed one mean something else
				bool isRunning = (_round.PlaylistEntry == std::uint32_t(index + 1) && !_context.GetDraft().IsChanged(ServerConfigDraft::Playlist));

				Rectf upper, lower;
				PanelParts::DrawTwoLineRow(painter, row, picked, hover, upper, lower);
				painter.PushClip(row);
				String title = format("{}. {}", index + 1, levelName);
				if (level != nullptr && !level->Title.empty()) {
					title = String(title + " - "_s + level->Title);
				}
				if (isRunning) {
					// TRANSLATORS: Mark of the entry of the playlist that is being played
					PanelParts::DrawRightText(painter, upper, _x("admin", "Playing"), Theme::TextAccent);
				}
				painter.PushClip(upper);
				painter.TextInRect(title, upper, isMissing ? Theme::TextDanger : isRunning ? Theme::TextAccent : Theme::Text);
				painter.PopClip();

				String details(OptionForm::GetGameModeTitle(GetGameMode(entry)));
				if (isMissing) {
					details = _x("admin", "This level doesn't exist, it will be skipped");
				} else if (!_areValid[index]) {
					details = _x("admin", "Something in it isn't valid, the server ignores it");
				} else {
					for (const ServerOption& option : ServerOption::GetAll()) {
						if (option.IsRound() && option.Type != ServerOptionType::GameMode && entry.isMember(std::string_view(option.Name))) {
							details = String(details + " - "_s + OptionForm::GetLabel(option) + ": "_s + OptionForm::DescribeValue(option, entry[std::string_view(option.Name)]));
						}
					}
				}
				painter.TextInRect(details, lower, isMissing || _areValid[index] ? Theme::TextDim : Theme::TextWarning);
				painter.PopClip();
			}
		};
	}

	std::unique_ptr<IPanelPage> CreatePlaylistPage(IPanelContext& context)
	{
		return std::make_unique<PlaylistPage>(context);
	}
}

#endif
