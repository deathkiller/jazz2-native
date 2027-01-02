#include "IPanelPage.h"

#if defined(WITH_ADMIN_PANEL)

#include <algorithm>

#include <Containers/StringConcatenable.h>
#include <Core/I18n.h>
#include <IO/FileSystem.h>

using namespace Death;
using namespace Death::Containers::Literals;
using namespace Death::IO;

namespace Jazz2::UI::Administration
{
	namespace
	{
		String DescribeSize(std::uint64_t size)
		{
			constexpr std::uint64_t BytesInMB = 1024 * 1024;
			// TRANSLATORS: Size of a level pack
			return (size < BytesInMB ? _fx("admin", "{} kB", (size + 1023) / 1024) : _fx("admin", "{:.1f} MB", double(size) / BytesInMB));
		}

		class ProgressBar : public Element
		{
			DEATH_RUNTIME_OBJECT(Element);

		public:
			explicit ProgressBar(Function<std::int32_t()>&& percentFunc)
				: _percentFunc(Death::move(percentFunc))
			{
				Height = 5.0f;
			}

			void Draw(Painter& painter) override
			{
				painter.RoundRect(Bounds, Theme::InputFill);
				float width = Bounds.W * std::clamp<std::int32_t>(_percentFunc(), 0, 100) * 0.01f;
				if (width >= 1.0f) {
					painter.RoundRect(Rectf(Bounds.X, Bounds.Y, width, Bounds.H), Theme::Accent);
				}
			}

		private:
			Function<std::int32_t()> _percentFunc;
		};

		class PacksPage : public IPanelPage
		{
		public:
			explicit PacksPage(IPanelContext& context)
				: _context(context), _hasState(false), _list(nullptr)
			{
			}

			AdminPage GetPage() const override {
				return AdminPage::Packs;
			}

			StringView GetTitle() const override {
				// TRANSLATORS: Page of the administration panel
				return _x("admin", "Level Packs");
			}

			void Create(Stack& content) override
			{
				auto* notice = content.Add<WrappedLabel>(_x("admin", "Level packs can't be installed on this server"), Theme::TextWarning);
				notice->IsVisibleFunc = [this]() { return (_hasState && !_state.IsAvailable); };

				auto* search = content.Add<TextBox>(_filter);
				search->Placeholder = _x("admin", "Search");
				search->OnChanged = [this](StringView text) {
					_filter = text;
					Filter();
				};

				_list = PanelParts::AddList(content);
				_list->RowHeight = PanelParts::TwoLineRowHeight;
				_list->CountFunc = [this]() { return std::int32_t(_shown.size()); };
				_list->RowText = [this](std::int32_t index) { return (GetPack(index) != nullptr ? GetPack(index)->Title : String()); };
				_list->DrawRow = [this](Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover) { DrawRow(painter, index, row, picked, hover); };
				_list->OnSelectionChanged = [this](std::int32_t index) { _selectedId = (GetPack(index) != nullptr ? GetPack(index)->Id : String()); };
				_list->OnContextMenu = [this](std::int32_t, Vector2f pos) { ShowMenu(pos); };

				CreateTaskBar(content);

				auto* buttons = content.Add<WrapStack>(Theme::Spacing);
				// TRANSLATORS: Button that offers where a level pack can be installed from
				auto* install = buttons->Add<Button>(_x("admin", "Install"), StockIcon::Plus);
				install->OnClick = [this, install]() { ShowInstallMenu(Vector2f(install->Bounds.X, install->Bounds.Y + install->Bounds.H)); };
				install->IsEnabledFunc = [this]() { return (_state.IsAvailable && !IsBusy()); };
				auto* add = buttons->Add<Button>(_x("admin", "Add to Playlist..."), StockIcon::None, [this]() { AddToPlaylist(); });
				add->IsEnabledFunc = [this]() { return (GetSelected() != nullptr); };
				add->IsVisibleFunc = [this]() { return CanChangePlaylist(); };
				auto* remove = buttons->Add<Button>(_x("admin", "Remove"), StockIcon::Delete, [this]() { Remove(); });
				remove->IsEnabledFunc = [this]() { return CanRemove(); };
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
				AdminPackState previous = Death::move(_state);
				_state = snapshot.LevelPacks;
				if (_hasState) {
					if (_state.LastNumber != previous.LastNumber) {
						_context.GetSurface().ShowToast(DescribeResult(_state.LastResult, _state.LastName),
							_state.LastResult == AdminPackResult::Success ? StockIcon::Check : StockIcon::Warning);
					}
					bool isSame = (_state.Packs.size() == previous.Packs.size());
					for (std::size_t i = 0; i < _state.Packs.size() && isSame; i++) {
						isSame = (_state.Packs[i].Id == previous.Packs[i].Id);
					}
					if (!isSame) {
						_context.ReloadLevels();
					}
				}
				_hasState = true;
				Filter();
			}

		private:
			IPanelContext& _context;
			AdminPackState _state;
			bool _hasState;
			SmallVector<std::uint32_t, 0> _shown;	// Indices of packs that match the filter
			String _filter;
			String _selectedId;
			String _directory;						// Where the last archive was chosen
			VirtualList* _list;

			const AdminPack* GetPack(std::int32_t index) const {
				return (index >= 0 && index < std::int32_t(_shown.size()) ? &_state.Packs[_shown[index]] : nullptr);
			}

			const AdminPack* GetSelected() const {
				return (_list != nullptr ? GetPack(_list->GetSelected()) : nullptr);
			}

			bool CanChangePlaylist() const {
				return PanelParts::CanChangeConfig(_context);
			}

			bool IsBusy() const {
				return (_state.Task != AdminPackTask::None || _context.GetClient().GetUploadPercent() >= 0);
			}

			bool CanRemove() const {
				const AdminPack* pack = GetSelected();
				return (pack != nullptr && !pack->IsPlayed && _state.Task != AdminPackTask::Install);
			}

			void CreateTaskBar(Stack& content)
			{
				auto getPercent = [this]() {
					// Of an own upload it's known right away
					std::int32_t percent = _context.GetClient().GetUploadPercent();
					return (percent >= 0 ? percent : std::int32_t(_state.TaskPercent));
				};
				auto* bar = content.Add<Stack>(Orientation::Vertical, Theme::Spacing);
				bar->IsVisibleFunc = [this]() { return IsBusy(); };
				auto* row = bar->Add<Stack>(Orientation::Horizontal, Theme::Spacing);
				auto* label = row->Add<Label>();
				label->Flex = 1.0f;
				label->TextFunc = [this, getPercent]() {
					bool isInstalling = (_state.Task == AdminPackTask::Install && _context.GetClient().GetUploadPercent() < 0);
					// TRANSLATORS: What is being done with a level pack, {} are its name and number of percents
					return (isInstalling ? _fx("admin", "Installing \"{}\" - {}%", _state.TaskName, getPercent()) : _fx("admin", "Uploading \"{}\" - {}%", _state.TaskName, getPercent()));
				};
				row->Add<Button>(_x("admin", "Cancel"), StockIcon::Close, [this]() {
					if (!_context.GetClient().CancelUpload()) {
						_context.Execute(AdminAction(AdminActionType::CancelPackTask, {}), {});
					}
				});
				bar->Add<ProgressBar>(getPercent);
			}

			void Filter()
			{
				_shown.clear();
				std::int32_t selected = -1;
				for (std::size_t i = 0; i < _state.Packs.size(); i++) {
					const AdminPack& pack = _state.Packs[i];
					if (!_filter.empty() && !PanelParts::MatchesFilter(String(pack.Title + " "_s + pack.Authors + " +"_s + pack.Id), _filter)) {
						continue;
					}
					if (!_selectedId.empty() && pack.Id == _selectedId) {
						selected = std::int32_t(_shown.size());
					}
					_shown.push_back(std::uint32_t(i));
				}
				if (_list != nullptr) {
					_list->SetSelected(selected, false);
					_list->EmptyText = (!_state.Packs.empty() ? _x("admin", "Nothing was found") : _hasState ? _x("admin", "No level packs are installed") : _x("admin", "Loading..."));
				}
			}

			void ShowInstallMenu(Vector2f pos)
			{
				SmallVector<MenuEntry, 0> entries;
				MenuEntry& file = entries.emplace_back();
				file.Label = _x("admin", "From This Device...");
				file.Icon = StockIcon::Folder;
				file.Execute = [this]() { ChooseFile(); };
				file.IsEnabled = [this]() { return (_context.GetClient().IsLocal() || _state.MaxUploadSize != 0); };
				entries.push_back(MenuEntry::Separator());
				for (const AdminPackArchive& archive : _state.Archives) {
					MenuEntry& entry = entries.emplace_back();
					// TRANSLATORS: Archive with a level pack on the server, {} are its name and size
					entry.Label = _fx("admin", "{} ({})", archive.Name, DescribeSize(archive.Size));
					entry.Execute = [this, name = archive.Name]() { _context.Execute(AdminAction(AdminActionType::InstallPack, name), {}); };
				}
				if (_state.Archives.empty()) {
					MenuEntry& entry = entries.emplace_back();
					// TRANSLATORS: Shown in a menu instead of archives with level packs, keep the name of the folder as it is
					entry.Label = _x("admin", "No archives in LevelPacks/Archives of the server");
					entry.IsEnabled = []() { return false; };
				}
				PopupMenu::Show(_context.GetSurface(), Death::move(entries), pos);
			}

			void ChooseFile()
			{
				SmallVector<FileRoot, 4> roots;
#if defined(DEATH_TARGET_ANDROID)
				String home = fs::GetExternalStorage();
				String downloads = fs::CombinePath(home, "Download"_s);
#elif defined(DEATH_TARGET_WINDOWS) || defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_EMSCRIPTEN) || \
	defined(__linux__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
				String home = fs::GetHomeDirectory();
				String downloads = fs::CombinePath(home, "Downloads"_s);
#else
				// The consoles have no home folder and don't even link what looks it up (see DocumentFiles)
				String home, downloads;
#endif
				if (!home.empty()) {
					if (fs::DirectoryExists(downloads)) {
						// TRANSLATORS: Name of a place in the file dialog, the folder with downloaded files
						roots.push_back({ _x("admin", "Downloads"), downloads, false });
					}
					// TRANSLATORS: Name of a place in the file dialog, the folder of the user
					roots.push_back({ _x("admin", "Home"), home, false });
				}
				FileDialog::Show(_context.GetSurface(), _x("admin", "Install Level Pack"), FileDialogMode::Open, Death::move(roots), ".zip"_s, _directory, {}, [this](StringView path) {
					_directory = fs::GetDirectoryName(path);
					if (!_context.GetClient().IsLocal() && fs::GetFileSize(path) > std::int64_t(_state.MaxUploadSize)) {
						// TRANSLATORS: {} is number of megabytes
						_context.GetSurface().ShowToast(_fx("admin", "The archive is too large, the server takes at most {} MB", _state.MaxUploadSize / (1024 * 1024)), StockIcon::Warning);
						return;
					}
					_context.InstallPack(path);
				});
			}

			void AddToPlaylist()
			{
				if (const AdminPack* pack = GetSelected()) {
					// The page can be closed by it and the pack with it
					String id = pack->Id;
					_context.AddPackToPlaylist(id);
				}
			}

			void Remove()
			{
				const AdminPack* pack = GetSelected();
				if (pack == nullptr) {
					return;
				}
				// TRANSLATORS: Question in a window, {} is name of a level pack
				String text = _fx("admin", "Remove the level pack \"{}\"?", pack->Title);
				if (pack->PlaylistCount > 0) {
					// TRANSLATORS: Follows a question whether to remove a level pack, {} is number of rounds
					text = String(text + "\n\n"_s + _fnx("admin", "{} round of the playlist uses it, it will be skipped.", "{} rounds of the playlist use it, they will be skipped.",
						pack->PlaylistCount, pack->PlaylistCount));
				}
				PanelParts::Confirm(_context.GetSurface(), _x("admin", "Level Packs"), text, _x("admin", "Remove"), [this, id = pack->Id]() {
					_context.Execute(AdminAction(AdminActionType::RemovePack, id), _x("admin", "The level pack was removed"));
				});
			}

			void ShowMenu(Vector2f pos)
			{
				if (GetSelected() == nullptr) {
					return;
				}
				SmallVector<MenuEntry, 0> entries;
				if (CanChangePlaylist()) {
					MenuEntry& add = entries.emplace_back();
					add.Label = _x("admin", "Add to Playlist...");
					add.Execute = [this]() { AddToPlaylist(); };
				}
				MenuEntry& remove = entries.emplace_back();
				remove.Label = _x("admin", "Remove");
				remove.Execute = [this]() { Remove(); };
				remove.IsEnabled = [this]() { return CanRemove(); };
				PopupMenu::Show(_context.GetSurface(), Death::move(entries), pos);
			}

			static String DescribeResult(AdminPackResult result, StringView name)
			{
				switch (result) {
					// TRANSLATORS: Messages after a level pack was installed or not, {} is name of the archive
					case AdminPackResult::Success: return _fx("admin", "\"{}\" was installed", name);
					case AdminPackResult::Cancelled: return _fx("admin", "\"{}\" wasn't installed, it was cancelled", name);
					case AdminPackResult::InvalidArchive: return _fx("admin", "\"{}\" isn't a valid ZIP archive", name);
					case AdminPackResult::NoLevels: return _fx("admin", "\"{}\" contains no levels", name);
					case AdminPackResult::NameConflict: return _fx("admin", "\"{}\" contains different files of the same name", name);
					case AdminPackResult::TooLarge: return _fx("admin", "\"{}\" contains too large files", name);
					case AdminPackResult::NotSaved: return _fx("admin", "\"{}\" can't be saved, the reason is in the log of the server", name);
					default: return _fx("admin", "\"{}\" can't be installed right now", name);
				}
			}

			void DrawRow(Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover)
			{
				const AdminPack* pack = GetPack(index);
				if (pack == nullptr) {
					return;
				}
				Rectf upper, lower;
				PanelParts::DrawTwoLineRow(painter, row, picked, hover, upper, lower);
				painter.PushClip(row);
				// TRANSLATORS: Mark of a level pack when one of its levels is being played
				String mark = (pack->IsPlayed ? String(_x("admin", "Playing")) : DescribeSize(pack->Size));
				PanelParts::DrawRightText(painter, upper, mark, pack->IsPlayed ? Theme::TextAccent : Theme::TextDim);
				painter.PushClip(upper);
				painter.TextInRect(pack->Title, upper, pack->IsPlayed ? Theme::TextAccent : Theme::Text);
				painter.PopClip();

				// TRANSLATORS: A level pack without levels, only with scripts the server can run in any level
				String details = String("+"_s + pack->Id + " - "_s + (pack->LevelCount == 0 ? String(_x("admin", "only mutators")) : _fnx("admin", "{} level", "{} levels", pack->LevelCount, pack->LevelCount)));
				if (pack->EpisodeCount > 0) {
					details = String(details + " - "_s + _fnx("admin", "{} episode", "{} episodes", pack->EpisodeCount, pack->EpisodeCount));
				}
				if (pack->PlaylistCount > 0) {
					// TRANSLATORS: How many entries of the playlist use a level pack
					details = String(details + " - "_s + _fnx("admin", "{} round of the playlist", "{} rounds of the playlist", pack->PlaylistCount, pack->PlaylistCount));
				}
				if (pack->HasScripts) {
					details = String(details + " - "_s + _x("admin", "with scripts"));
				}
				if (!pack->Authors.empty()) {
					details = String(details + " - "_s + pack->Authors);
				}
				if (pack->MissingCount > 0) {
					// TRANSLATORS: Levels of a level pack need files that are neither in the pack nor in the game, {} is their number
					details = String(_fnx("admin", "{} file is missing", "{} files are missing", pack->MissingCount, pack->MissingCount) + " - "_s + details);
				}
				painter.TextInRect(details, lower, pack->MissingCount > 0 ? Theme::TextWarning : Theme::TextDim);
				painter.PopClip();
			}
		};
	}

	std::unique_ptr<IPanelPage> CreatePacksPage(IPanelContext& context)
	{
		return std::make_unique<PacksPage>(context);
	}
}

#endif
