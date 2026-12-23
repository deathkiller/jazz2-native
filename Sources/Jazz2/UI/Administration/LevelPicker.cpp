#include "OptionForm.h"

#if defined(WITH_ADMIN_PANEL)

#include "../../Formats/LevelPreview.h"
#include "../../../nCine/Input/InputEvents.h"

#include <algorithm>
#include <cmath>

#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Core/I18n.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::UI::Administration
{
	namespace
	{
		// Where levels come from, by the name of their episode
		enum class LevelSource
		{
			Custom,
			Episodes,
			Packs
		};

		LevelSource GetSource(StringView levelName)
		{
			return (levelName.hasPrefix('+') ? LevelSource::Packs : levelName.hasPrefix("unknown/"_s) ? LevelSource::Custom : LevelSource::Episodes);
		}

		// Levels are named "+<id>/<level>" or "+<id>_<episode>/<level>"
		bool IsOfPack(StringView levelName, StringView packId)
		{
			return (levelName.size() > packId.size() + 1 && levelName[0] == '+' && levelName.exceptPrefix(1).hasPrefix(packId) &&
				(levelName[packId.size() + 1] == '/' || levelName[packId.size() + 1] == '_'));
		}

		// Episode of a level with the slash, or the whole name if there's none
		StringView GetFolder(StringView levelName)
		{
			auto parts = levelName.partition('/');
			return levelName.prefix(parts[1].end());
		}

		/** Picks levels of the server, which are shown in folders as in the file dialog of the level editor, with the picture and details of the selected one */
		class LevelPickerDialog : public Dialog
		{
			DEATH_RUNTIME_OBJECT(Dialog);

		public:
			LevelPickerDialog(IPanelContext& context, bool allowsSeveral, bool offersGameMode, StringView packId, StringView current,
				Function<void(ArrayView<const String>, MpGameMode)>&& callback)
				: Dialog(allowsSeveral ? _x("admin", "Add Levels") : _x("admin", "Choose a Level")), _context(context), _allowsSeveral(allowsSeveral), _packId(packId),
					_source(!packId.empty() ? LevelSource::Packs : LevelSource::Custom), _current(current), _gameMode(MpGameMode::Unknown), _areRowsValid(false),
					_isCheckPressed(false), _hasPendingFolder(false), _infoDelay(0.0f), _callback(Death::move(callback)), _alive(std::make_shared<bool>(true))
			{
				Stack* content = GetContent();
				if (packId.empty()) {
					auto* sources = content->Add<WrapStack>(2.0f);
					// TRANSLATORS: Places where levels of the server are, in the window for choosing a level
					AddSource(*sources, _x("admin", "Custom Levels"), LevelSource::Custom);
					AddSource(*sources, _x("admin", "Episodes"), LevelSource::Episodes);
					AddSource(*sources, _x("admin", "Level Packs"), LevelSource::Packs);
				}
				_search = content->Add<TextBox>();
				_search->Placeholder = _x("admin", "Search in all levels");
				_search->OnChanged = [this](StringView text) {
					_filter = text;
					_areRowsValid = false;
					UpdateRows();
					// The level that was selected can be at another row now, or nowhere
					SelectRow(String(_selectedName));
				};

				auto* listRow = content->Add<Stack>(Orientation::Horizontal, Theme::Spacing * 2.0f);
				listRow->Flex = 1.0f;
				_scroll = listRow->Add<ScrollView>();
				_scroll->Flex = 1.0f;
				_list = _scroll->SetContent<VirtualList>();
				_list->RowHeight = Theme::RowHeight + 4.0f;
				_list->CountFunc = [this]() {
					UpdateRows();
					_list->EmptyText = (_context.GetLevels() == nullptr ? _x("admin", "Loading...") : _x("admin", "Nothing was found"));
					return std::int32_t(_rows.size());
				};
				_list->RowText = [this](std::int32_t index) { return (IsValid(index) ? _rows[index].Label : String()); };
				_list->RowTooltip = [this](std::int32_t index) { return (IsValid(index) && _rows[index].Type == RowType::Level ? DescribeRow(_rows[index]) : String()); };
				_list->DrawRow = [this](Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover) { DrawRow(painter, index, row, picked, hover); };
				_list->OnRowPressed = [this](std::int32_t index, Vector2f pos, const PointerEvent& event) {
					// The box at the left, or the whole row with Ctrl
					_isCheckPressed = (_allowsSeveral && (pos.X < GetCheckWidth(_context.GetSurface().GetScale()) || (event.Modifiers & std::int32_t(KeyMod::Ctrl)) != 0));
					if (_isCheckPressed) {
						Toggle(index);
					}
				};
				_list->OnActivated = [this](std::int32_t index) {
					if (!_isCheckPressed) {
						Activate(index);
					}
					_isCheckPressed = false;
				};
				_list->OnSelectionChanged = [this](std::int32_t) { OnLevelSelected(); };
				_details = listRow->Add<FileDetails>();
				_details->IsVisibleFunc = [this]() { return HasRoomForDetails(); };

				if (offersGameMode) {
					auto* form = content->Add<Form>();
					form->LabelGap = Theme::Spacing * 3.0f;
					auto* row = form->AddRow(_x("admin", "Game mode"));
					auto* dropdown = row->Add<Dropdown>([this]() {
						// TRANSLATORS: The game mode of added levels is the one from the options of the server
						return String(_gameMode == MpGameMode::Unknown ? _x("admin", "The one of the server") : OptionForm::GetGameModeTitle(_gameMode));
					}, [this](SmallVectorImpl<MenuEntry>& entries) {
						MenuEntry inherited;
						inherited.Label = _x("admin", "The one of the server");
						inherited.Execute = [this]() { _gameMode = MpGameMode::Unknown; };
						inherited.IsChecked = [this]() { return (_gameMode == MpGameMode::Unknown); };
						entries.push_back(Death::move(inherited));
						entries.push_back(MenuEntry::Separator());
						OptionForm::AddGameModeEntries(entries, [this]() { return _gameMode; }, [this](MpGameMode gameMode) { _gameMode = gameMode; });
					});
					dropdown->Flex = 1.0f;
				}

				auto* accept = AddButton(allowsSeveral ? _x("admin", "Add") : _x("admin", "Choose"), [this]() { Accept(); }, true);
				accept->IsEnabledFunc = [this]() { return (!_picked.empty() || GetSelectedLevel() != nullptr); };
				AddButton(_x("admin", "Cancel"), [this]() { Close(); });
				if (allowsSeveral) {
					auto count = std::make_unique<Label>(StringView(), Theme::TextDim);
					count->TextFunc = [this]() {
						std::uint32_t pickedCount = std::uint32_t(_picked.size());
						// TRANSLATORS: Number of levels that will be added to the playlist
						return (pickedCount != 0 ? _fnx("admin", "{} level picked", "{} levels picked", pickedCount, pickedCount) : String());
					};
					_buttons->InsertChild(0, Death::move(count));
				}
			}

			TextBox* GetSearch() const {
				return _search;
			}

			Vector2f Measure(const Context& dialogContext, Vector2f available) override
			{
				// As large as the window lets, but not more than what is needed, and always the same whatever is in the list
				float scale = std::max(dialogContext.Scale, 0.5f);
				Width = std::floor(std::min(available.X / scale, 620.0f));
				Height = std::floor(std::min(available.Y * 0.94f / scale, 380.0f));
				return Dialog::Measure(dialogContext, available);
			}

			void Update(float timeMult) override
			{
				if (_hasPendingFolder) {
					// Not while the list still handles the click
					_hasPendingFolder = false;
					String left = _folder;
					_folder = _pendingFolder;
					_areRowsValid = false;
					UpdateRows();
					// Back at the folder that was left
					SelectRow(_folder.empty() ? StringView(left) : StringView());
				}
				if (!_current.empty() && _context.GetLevels() != nullptr) {
					ShowCurrent();
				}
				if (_infoDelay > 0.0f) {
					_infoDelay -= timeMult;
					if (_infoDelay <= 0.0f) {
						RequestInfo();
					}
				}
				Dialog::Update(timeMult);
			}

		private:
			enum class RowType : std::uint8_t
			{
				Up,
				Folder,
				Level
			};

			struct Row {
				RowType Type;
				String Name;		// "<episode>/<level>", or "<episode>/" of a folder
				String Label;
				String Note;		// Dim text after the label
				std::uint8_t Flags;	// Of a level, see AdminLevel
			};

			struct KnownInfo {
				String Name;
				AdminLevelInfo Info;
				bool IsValid;
			};

			IPanelContext& _context;
			bool _allowsSeveral;
			String _packId;
			LevelSource _source;
			String _folder;			// Folder that is open with the slash, empty if folders are listed
			String _filter;
			String _current;		// Shown once the levels are known
			MpGameMode _gameMode;
			SmallVector<Row, 0> _rows;
			bool _areRowsValid;
			// Names in the order they were picked in, it's the order they're added in
			SmallVector<String, 0> _picked;
			bool _isCheckPressed;
			bool _hasPendingFolder;
			String _pendingFolder;
			String _selectedName;
			float _infoDelay;		// Until details of the selected level are asked for, not for every level the keys go through
			SmallVector<KnownInfo, 0> _infos;
			Function<void(ArrayView<const String>, MpGameMode)> _callback;
			std::shared_ptr<bool> _alive;
			TextBox* _search;
			ScrollView* _scroll;
			VirtualList* _list;
			FileDetails* _details;

			static float GetCheckWidth(float scale) {
				return std::round((Theme::Padding * 2.0f + 10.0f) * scale);
			}

			bool IsValid(std::int32_t index) const {
				return (index >= 0 && index < std::int32_t(_rows.size()));
			}

			const Row* GetSelectedLevel() const {
				std::int32_t index = _list->GetSelected();
				return (IsValid(index) && _rows[index].Type == RowType::Level ? &_rows[index] : nullptr);
			}

			bool HasRoomForDetails() const {
				constexpr float MinListWidth = 190.0f;
				return (Bounds.W <= 0.0f || Bounds.W >= (MinListWidth + FileDetails::ColumnWidth) * _context.GetSurface().GetScale());
			}

			void AddSource(Stack& sources, StringView title, LevelSource source)
			{
				auto* button = sources.Add<Button>(title, StockIcon::Folder, [this, source]() {
					_source = source;
					_folder = {};
					_filter = {};
					_search->Text = {};
					_areRowsValid = false;
					UpdateRows();
					SelectRow({});
				});
				button->Style = ButtonStyle::Flat;
				button->Height = Theme::ButtonHeight + 2.0f;
				button->IsCheckedFunc = [this, source]() { return (_filter.empty() && _source == source); };
			}

			// Title of an episode or a level pack, or its name if it has none
			String GetFolderLabel(StringView folder) const
			{
				const AdminLevel* episode = PanelParts::FindLevel(_context, folder);
				String title = (episode != nullptr && !episode->Title.empty() ? episode->Title : String(folder.exceptSuffix(1)));
				if (folder.hasPrefix('+')) {
					// An episode of a level pack is shown with the name of the pack
					auto parts = folder.exceptSuffix(1).partition('_');
					if (!parts[1].empty()) {
						if (const AdminLevel* pack = PanelParts::FindLevel(_context, String(parts[0] + "/"_s))) {
							return String(pack->Title + " - "_s + title);
						}
					}
				}
				return title;
			}

			static String DescribeRow(const Row& row)
			{
				// TRANSLATORS: Tooltip of a level in the window for choosing a level, {} is name of its file
				return ((row.Flags & AdminLevel::FirstFlag) != 0 ? _fx("admin", "{} - the episode begins here", row.Name) : row.Name);
			}

			void AddLevelRow(const AdminLevel& level, bool withFolder)
			{
				Row& row = _rows.emplace_back();
				row.Type = RowType::Level;
				row.Name = level.Name;
				row.Flags = level.Flags;
				StringView name = (withFolder ? StringView(level.Name) : level.Name.exceptPrefix(GetFolder(level.Name).size()));
				row.Label = (level.Title.empty() ? name : StringView(level.Title));
				row.Note = (level.Title.empty() ? String() : String("("_s + name + ")"_s));
			}

			void UpdateRows()
			{
				const auto* levels = _context.GetLevels();
				if (levels == nullptr) {
					_rows.clear();
					_areRowsValid = false;
				}
				if (levels == nullptr || _areRowsValid) {
					return;
				}
				_areRowsValid = true;
				_rows.clear();

				if (!_filter.empty()) {
					for (const AdminLevel& level : *levels) {
						if (!level.IsEpisode() && (_packId.empty() || IsOfPack(level.Name, _packId)) && PanelParts::MatchesFilter(String(level.Name + " "_s + level.Title), _filter)) {
							AddLevelRow(level, true);
						}
					}
					return;
				}

				auto isOffered = [this](const AdminLevel& level) {
					return (!level.IsEpisode() && GetSource(level.Name) == _source && (_packId.empty() || IsOfPack(level.Name, _packId)));
				};
				if (_source != LevelSource::Custom && _folder.empty()) {
					// Levels of an episode follow each other
					std::uint32_t count = 0;
					for (const AdminLevel& level : *levels) {
						if (!isOffered(level)) {
							continue;
						}
						StringView folder = GetFolder(level.Name);
						if (_rows.empty() || _rows.back().Name != folder) {
							Row& row = _rows.emplace_back();
							row.Type = RowType::Folder;
							row.Name = folder;
							row.Label = GetFolderLabel(folder);
							count = 0;
						}
						_rows.back().Note = format("({})", ++count);
					}
					if (_packId.empty() || _rows.size() != 1) {
						// The names aren't shown, so the order wouldn't make sense
						nCine::sort(_rows.begin(), _rows.end(), [](const Row& a, const Row& b) {
							return (a.Label < b.Label);
						});
						return;
					}
					// Nothing to choose from, so its levels are listed right away
					_folder = _rows[0].Name;
					_rows.clear();
				} else if (!_folder.empty() && _source != LevelSource::Custom) {
					Row& row = _rows.emplace_back();
					row.Type = RowType::Up;
					row.Label = ".."_s;
				}
				for (const AdminLevel& level : *levels) {
					if (isOffered(level) && (_source == LevelSource::Custom || GetFolder(level.Name) == _folder)) {
						AddLevelRow(level, false);
					}
				}
			}

			void SelectRow(StringView name)
			{
				std::int32_t selected = -1;
				for (std::size_t i = 0; i < _rows.size() && !name.empty(); i++) {
					if (_rows[i].Name.size() == name.size() && StringUtils::equalsIgnoreCase(_rows[i].Name, name)) {
						selected = std::int32_t(i);
						break;
					}
				}
				_list->SetSelected(selected, selected >= 0);
				if (selected < 0) {
					_scroll->ScrollTo(0.0f, true);
				}
				OnLevelSelected();
			}

			void ShowCurrent()
			{
				String current = Death::move(_current);
				_current = {};
				if (const AdminLevel* level = PanelParts::FindLevel(_context, current)) {
					_source = GetSource(level->Name);
					_folder = (_source != LevelSource::Custom ? GetFolder(level->Name) : StringView());
					_areRowsValid = false;
					UpdateRows();
					SelectRow(level->Name);
				}
			}

			std::int32_t FindPicked(StringView name) const
			{
				for (std::size_t i = 0; i < _picked.size(); i++) {
					if (_picked[i] == name) {
						return std::int32_t(i);
					}
				}
				return -1;
			}

			// Calls the function with every level in a folder that is offered
			void ForEachLevelIn(StringView folder, Function<void(const AdminLevel&)>&& function) const
			{
				if (const auto* levels = _context.GetLevels()) {
					for (const AdminLevel& level : *levels) {
						if (!level.IsEpisode() && GetFolder(level.Name) == folder) {
							function(level);
						}
					}
				}
			}

			bool IsPicked(const Row& row) const
			{
				if (row.Type == RowType::Level) {
					return (FindPicked(row.Name) >= 0);
				}
				bool areAllPicked = (row.Type == RowType::Folder);
				if (areAllPicked) {
					ForEachLevelIn(row.Name, [&](const AdminLevel& level) { areAllPicked &= (FindPicked(level.Name) >= 0); });
				}
				return areAllPicked;
			}

			void SetPicked(StringView name, bool isPicked)
			{
				std::int32_t position = FindPicked(name);
				if (isPicked && position < 0) {
					_picked.push_back(name);
				} else if (!isPicked && position >= 0) {
					_picked.erase(&_picked[position]);
				}
			}

			void Toggle(std::int32_t index)
			{
				if (!IsValid(index) || _rows[index].Type == RowType::Up) {
					return;
				}
				const Row& row = _rows[index];
				bool isPicked = !IsPicked(row);
				if (row.Type == RowType::Level) {
					SetPicked(row.Name, isPicked);
				} else {
					ForEachLevelIn(row.Name, [&](const AdminLevel& level) { SetPicked(level.Name, isPicked); });
				}
			}

			void Activate(std::int32_t index)
			{
				if (!IsValid(index)) {
					return;
				}
				if (_rows[index].Type != RowType::Level) {
					_hasPendingFolder = true;
					_pendingFolder = (_rows[index].Type == RowType::Folder ? _rows[index].Name : String());
				} else if (_allowsSeveral) {
					Toggle(index);
				} else {
					Accept();
				}
			}

			void Accept()
			{
				if (_picked.empty()) {
					const Row* row = GetSelectedLevel();
					if (row == nullptr) {
						return;
					}
					_picked.push_back(row->Name);
				}
				// Nothing of the window can be used after it's closed
				auto callback = Death::move(_callback);
				auto picked = Death::move(_picked);
				MpGameMode gameMode = _gameMode;
				Close();
				callback(picked, gameMode);
			}

			void OnLevelSelected()
			{
				constexpr float DelayFrames = 6.0f;

				const Row* row = GetSelectedLevel();
				_selectedName = (row != nullptr ? row->Name : String());
				_infoDelay = 0.0f;
				if (row == nullptr) {
					_details->Show({});
				} else if (!ShowKnownInfo()) {
					_infoDelay = DelayFrames;
				}
			}

			bool ShowKnownInfo()
			{
				for (const KnownInfo& known : _infos) {
					if (known.Name == _selectedName) {
						_details->Show(known.IsValid ? DescribeLevel(known.Info) : FileInfo());
						return true;
					}
				}
				return false;
			}

			void RequestInfo()
			{
				// One preview is larger than everything else about the level
				static constexpr std::size_t MaxKnownInfos = 100;

				if (_selectedName.empty()) {
					return;
				}
				_context.GetClient().Execute(AdminAction(AdminActionType::GetLevelInfo, _selectedName), [this, alive = std::weak_ptr<bool>(_alive), name = _selectedName](AdminActionResult result, StringView output) {
					if (alive.expired()) {
						return;
					}
					if (_infos.size() >= MaxKnownInfos) {
						_infos.erase(&_infos[0]);
					}
					KnownInfo& known = _infos.emplace_back();
					known.Name = name;
					known.IsValid = (result == AdminActionResult::Success && AdminLevelInfo::TryFromData(output, known.Info));
					if (name == _selectedName) {
						ShowKnownInfo();
					}
				});
			}

			static FileInfo DescribeLevel(const AdminLevelInfo& level)
			{
				FileInfo info;
				if (!level.Preview.empty() && !Formats::LevelPreview::Decode(arrayView(reinterpret_cast<const std::uint8_t*>(level.Preview.data()), level.Preview.size()), info.Rgba, info.ImageSize)) {
					info.Rgba.clear();
				}
				auto add = [&info](StringView label, StringView value) {
					if (!value.empty()) {
						info.Rows.push_back({ label, value });
					}
				};
				// TRANSLATORS: Labels of details of a level
				add(_x("admin", "Name"), level.Title);
				add(_x("admin", "Author"), level.Author);
				add(_x("admin", "Tile set"), level.TileSet);
				add(_x("admin", "Music"), level.Music);
				add(_x("admin", "Next level"), level.NextLevel);
				add(_x("admin", "Script"), level.Script);
				return info;
			}

			void DrawRow(Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover)
			{
				if (!IsValid(index)) {
					return;
				}
				const Row& item = _rows[index];
				if (picked) {
					painter.RoundRect(row, Theme::Selection);
				} else if (hover > 0.0f) {
					Colorf color = Theme::Hover;
					color.A *= hover;
					painter.RoundRect(row, color);
				}

				float padding = painter.Px(Theme::Padding);
				float x = row.X + padding;
				if (_allowsSeveral) {
					if (item.Type != RowType::Up) {
						float size = painter.Px(10.0f);
						Rectf box(x, std::round(row.Y + (row.H - size) * 0.5f), size, size);
						CheckBox::DrawBox(painter, box, IsPicked(item));
					}
					x = row.X + GetCheckWidth(painter.GetScale());
				}
				float iconSize = painter.Px(Theme::IconSize);
				bool isScripted = ((item.Flags & AdminLevel::ScriptFlag) != 0);
				IconId icon = (item.Type == RowType::Up ? StockIcon::Up : item.Type == RowType::Folder ? StockIcon::Folder :
					(item.Flags & AdminLevel::FirstFlag) != 0 ? StockIcon::FirstLevelFile : isScripted ? StockIcon::ScriptedLevelFile : StockIcon::LevelFile);
				painter.Icon(icon, Rectf(x, row.Y, iconSize, row.H), item.Type != RowType::Level ? Theme::Accent : isScripted ? Theme::IconScripted : Theme::IconColor);
				x += iconSize + padding;

				Rectf text(x, row.Y, std::max(row.X + row.W - padding - x, 0.0f), row.H);
				painter.PushClip(text);
				painter.TextInRect(item.Label, text, Theme::Text);
				if (!item.Note.empty()) {
					float labelWidth = painter.MeasureText(item.Label) + padding * 2.0f;
					painter.TextInRect(item.Note, Rectf(text.X + labelWidth, text.Y, std::max(text.W - labelWidth, 0.0f), text.H), Theme::TextDim);
				}
				painter.PopClip();
			}
		};
	}

	const AdminLevel* PanelParts::FindLevel(IPanelContext& context, StringView levelName)
	{
		const auto* levels = context.GetLevels();
		if (levels == nullptr) {
			return nullptr;
		}
		// The same as ContentResolver::ResolveLevelName() does
		String fullName = (levelName.contains('/') ? String(levelName) : String("unknown/"_s + levelName));
		for (const AdminLevel& level : *levels) {
			if (level.Name.size() == fullName.size() && StringUtils::equalsIgnoreCase(level.Name, fullName)) {
				return &level;
			}
		}
		return nullptr;
	}

	bool PanelParts::IsLevelMissing(IPanelContext& context, StringView levelName)
	{
		// An episode without a level means its first one, which only the server knows
		return (context.GetLevels() != nullptr && !levelName.hasSuffix('/') && FindLevel(context, levelName) == nullptr);
	}

	void PanelParts::ShowLevelPicker(IPanelContext& context, bool allowsSeveral, Function<void(ArrayView<const String>, MpGameMode)>&& callback, bool offersGameMode,
		StringView packId, StringView current)
	{
		auto dialog = std::make_unique<LevelPickerDialog>(context, allowsSeveral, offersGameMode, packId, current, Death::move(callback));
		TextBox* search = dialog->GetSearch();
		context.GetLevels();
		ShowModal(context.GetSurface(), Death::move(dialog), search);
	}
}

#endif
