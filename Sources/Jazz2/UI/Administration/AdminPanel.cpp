#include "AdminPanel.h"

#if defined(WITH_ADMIN_PANEL)

#include "OptionForm.h"
#include "../Windows/InterfaceScale.h"
#include "../../PreferencesCache.h"
#include "../../Multiplayer/NetworkManager.h"
#include "../../Utils/JsonFile.h"

#include "../../../nCine/Application.h"
#include "../../../nCine/Base/FrameTimer.h"

#include <algorithm>
#include <cmath>

#include <Containers/StringConcatenable.h>
#include <Core/I18n.h>
#include <Core/Json/JsonDocument.h>
#include <Core/Json/JsonValue.h>
#include <IO/FileSystem.h>

using namespace Death::Containers::Literals;
using namespace Death::IO;
using namespace Death::Json;

namespace Jazz2::UI::Administration
{
	namespace
	{
		constexpr float DefaultWidth = 540.0f;
		constexpr float DefaultHeight = 320.0f;
		// The panel is still usable in this room, the interface is never larger than it lets
		constexpr float MinWidth = 300.0f;
		constexpr float MinHeight = 210.0f;
		constexpr float NarrowWidth = 400.0f;
		constexpr float NavigationWidth = 114.0f;
		// How long the last message is shown, and how long to wait for data of a player, in frames
		constexpr float MessageTime = 3.5f * FrameTimer::FramesPerSecond;

		String GetSettingsPath()
		{
			return fs::CombinePath(PreferencesCache::GetDirectory(), "Jazz2.Admin.json"_s);
		}
	}

	AdminPanel::AdminPanel(Jazz2::Multiplayer::NetworkManager& networkManager)
		: _client(networkManager.GetAdminClient()), _surface(std::make_unique<Surface>()), _page(nullptr),
			_window(nullptr), _pageContainer(nullptr), _settings{}, _savedSettings{}, _isUnmovedDetached(false), _isDetached(false), _snapshotVersion(0), _markedPlayer(0), _wantedPlayer(0), _wantedPlayerTime(0.0f), _idleTime(0.0f), _hasLevels(false), _wantsLevels(false), _isWaitingForLevels(false), _areLevelsOutdated(false), _levelsTime(0.0f), _hasMutators(false), _isWaitingForMutators(false), _isClosed(false), _alive(std::make_shared<bool>(true))
	{
		LoadSettings();

		_surface->SetRoot<Stack>();
		OnInitializeViewport();

		_input = std::make_unique<SurfaceInput>(*_surface);
		_input->OnChangeScale = [this](std::int32_t direction) { ChangeScale(direction); };
		_input->OnSwitchPage = [this](std::int32_t direction) { SwitchPage(direction); };

		_pages.push_back(CreateOverviewPage(*this));
		_pages.push_back(CreatePlayersPage(*this));
		_pages.push_back(CreateBansPage(*this));
		_pages.push_back(CreateRoundPage(*this));
		_pages.push_back(CreatePlaylistPage(*this));
		_pages.push_back(CreatePacksPage(*this));
		_pages.push_back(CreateOptionsPage(*this));
		_pages.push_back(CreateAnnouncementsPage(*this));
		_pages.push_back(CreateAdminsPage(*this));
		_pages.push_back(CreateLogPage(*this));
	}

	AdminPanel::~AdminPanel()
	{
		SaveSettings();
		_client->OpenPage(AdminPage::None);
		// The elements refer to the pages
		_input = nullptr;
		_surface = nullptr;
	}

	AdminClient& AdminPanel::GetClient()
	{
		return *_client;
	}

	Surface& AdminPanel::GetSurface()
	{
		return *_surface;
	}

	void AdminPanel::OpenWindow()
	{
		if (_window == nullptr) {
			CreateWindow();
			OpenPage(*_pages[0]);
		} else {
			_surface->RaiseOverlay(_window);
		}
	}

	bool AdminPanel::IsDetached() const
	{
		return (_window != nullptr && _surface->IsDetached(_window));
	}

	bool AdminPanel::TakesInput(bool byGamepad) const
	{
		if (IsDetached() && !_surface->HasOverlaysInMainWindow()) {
			// The game is played next to it, keys belong to the window they're typed into, or to a menu, which never has the
			// focus, as that of a player clicked in the level. A gamepad belongs only to the game.
			return (!byGamepad && (_surface->IsDetachedFocused() || _surface->HasPopups()));
		}
		return (_window != nullptr || _surface->HasOverlays());
	}

	bool AdminPanel::TakesPointer() const
	{
		return (_surface->HasModalInMainWindow() || _surface->HasCapture() || _surface->IsOverInterface(_surface->GetPointerPos()));
	}

	bool AdminPanel::IsNarrow() const
	{
		return (_window != nullptr && _window->Bounds.W > 0.0f && _window->Bounds.W < NarrowWidth * _surface->GetScale());
	}

	void AdminPanel::CreateWindow()
	{
		// TRANSLATORS: Title of the window for admins of a server
		auto window = std::make_unique<Dialog>(_x("admin", "Server Administration"));
		_window = window.get();
		if (_settings.IsDetached && _surface->CanDetach()) {
			_isDetached = true;
			UpdateScale();
		}
		Vector2f screenSize = _surface->GetScreenSize() / _surface->GetScale();
		if (_isDetached) {
			// It isn't held by the game window
			screenSize = Vector2f(std::max(screenSize.X, _settings.Size.X), std::max(screenSize.Y, _settings.Size.Y));
		}
		window->Resizable = true;
		window->MinResizeSize = Vector2f(MinWidth, MinHeight);
		window->Width = std::clamp(_settings.Size.X > 0.0f ? _settings.Size.X : DefaultWidth, MinWidth, std::max(screenSize.X, MinWidth));
		window->Height = std::clamp(_settings.Size.Y > 0.0f ? _settings.Size.Y : DefaultHeight, MinHeight, std::max(screenSize.Y, MinHeight));
		window->OnCancel = [this]() { Close(); };
		// TRANSLATORS: Tooltips of buttons that change the size of the interface, {} is a shortcut
		window->AddTitleButton(StockIcon::ZoomOutSmall, _fx("admin", "Smaller interface ({})", "Ctrl+Shift+-"_s), [this]() { ChangeScale(-1); });
		window->AddTitleButton(StockIcon::ZoomInSmall, _fx("admin", "Larger interface ({})", "Ctrl+Shift++"_s), [this]() { ChangeScale(1); });

		Stack* content = window->GetContent();
		auto* top = content->Add<Stack>(Orientation::Horizontal, Theme::Spacing);
		auto* pageList = top->Add<Dropdown>([this]() { return String(_page != nullptr ? _page->GetTitle() : StringView()); },
			[this](SmallVectorImpl<MenuEntry>& entries) {
				for (auto& page : _pages) {
					if (!_client->CanOpenPage(page->GetPage())) {
						continue;
					}
					IPanelPage* p = page.get();
					MenuEntry entry;
					entry.Label = p->GetTitle();
					entry.Execute = [this, p]() { OpenPage(*p); };
					entry.IsChecked = [this, p]() { return (_page == p); };
					entries.push_back(Death::move(entry));
				}
			});
		pageList->Flex = 1.0f;
		top->IsVisibleFunc = [this]() { return IsNarrow(); };

		auto* body = content->Add<Stack>(Orientation::Horizontal, Theme::Padding);
		body->Flex = 1.0f;
		// It scrolls in a window that is too low for all of the pages
		auto* navigationScroll = body->Add<ScrollView>();
		navigationScroll->Width = NavigationWidth;
		navigationScroll->IsVisibleFunc = [this]() { return !IsNarrow(); };
		auto* navigation = navigationScroll->SetContent<Stack>(Orientation::Vertical, Theme::Spacing);
		for (auto& page : _pages) {
			IPanelPage* p = page.get();
			auto* button = navigation->Add<Button>(p->GetTitle(), StockIcon::None, [this, p]() { OpenPage(*p); });
			button->Style = ButtonStyle::Flat;
			button->TextAlign = Alignment::Left;
			button->IsCheckedFunc = [this, p]() { return (_page == p); };
			button->IsVisibleFunc = [this, p]() { return _client->CanOpenPage(p->GetPage()); };
		}
		auto* separator = body->Add<Separator>(Orientation::Vertical);
		separator->IsVisibleFunc = [this]() { return !IsNarrow(); };
		auto* right = body->Add<Stack>(Orientation::Vertical, Theme::Spacing);
		right->Flex = 1.0f;
		auto* pageContainer = right->Add<Panel>(PanelStyle::None, Orientation::Vertical, Theme::Spacing, Thickness());
		// Whatever wouldn't fit is cut off, it must not be drawn over the rest
		pageContainer->ClipContent = true;
		_pageContainer = pageContainer;
		_pageContainer->Flex = 1.0f;
		CreateDraftBar(*right);

		OverlayOptions options;
		options.Centered = !_settings.HasPosition;
		// On whole pixels, its text could be blurred otherwise
		Vector2f position = _settings.Position * _surface->GetScale();
		options.Position = Vector2f(std::round(position.X), std::round(position.Y));
		options.CloseOnOutsideClick = false;
		options.CloseWhileTyping = false;
		options.RestoreDetached = _settings.IsDetached;
		_surface->PrimaryWindow = _surface->PushOverlay(Death::move(window), Death::move(options));
	}

	void AdminPanel::OpenPage(IPanelPage& page)
	{
		if (!_client->CanOpenPage(page.GetPage())) {
			return;
		}
		if (_page != nullptr) {
			// Menus belong to the elements they were opened from
			_surface->ClosePopups();
			_page->OnLeave();
		}
		_page = &page;
		_client->OpenPage(page.GetPage());
		_snapshotVersion = _client->GetSnapshotVersion();
		_pageContainer->ClearChildren();
		page.Create(*_pageContainer);
	}

	void AdminPanel::Close()
	{
		if (!_draft.HasChanges()) {
			_isClosed = true;
			return;
		}
		MessageDialog::Show(*_surface, _x("admin", "Unsaved Changes"), _x("admin", "The configuration was changed, but the changes weren't applied."),
			{ _x("admin", "Apply"), _x("admin", "Discard"), _x("admin", "Cancel") }, [this](std::int32_t index) {
				if (index == 0) {
					ShowApplyDialog();
				} else if (index == 1) {
					_isClosed = true;
				}
			});
	}

	void AdminPanel::CreateDraftBar(Stack& content)
	{
		auto* bar = content.Add<Stack>(Orientation::Horizontal, Theme::Spacing);
		bar->IsVisibleFunc = [this]() { return (_page != nullptr && UsesConfiguration(_page->GetPage()) && _draft.HasChanges()); };
		auto* text = bar->Add<Label>(StringView(), Theme::TextWarning);
		text->Flex = 1.0f;
		text->TextFunc = [this]() {
			std::uint32_t count = _draft.GetChangeCount();
			// TRANSLATORS: {} is number of options that were changed, but not applied yet
			return _fnx("admin", "{} change", "{} changes", count, count);
		};
		auto* apply = bar->Add<Button>(_x("admin", "Apply"), StockIcon::Check, [this]() { ShowApplyDialog(); });
		apply->Style = ButtonStyle::Accent;
		bar->Add<Button>(_x("admin", "Discard"), StockIcon::None, [this]() { _draft.Discard(); });
	}

	void AdminPanel::ShowApplyDialog()
	{
		SmallVector<ServerConfigChange, 0> changes;
		_draft.GetChanges(changes);
		if (changes.empty()) {
			return;
		}

		auto dialog = std::make_unique<Dialog>(_x("admin", "Apply Changes"), true);
		Dialog* dialogPtr = dialog.get();
		// Lists can be long (mutators), they take more lines then
		dialog->MaxWrappedWidth = 380.0f;
		auto* form = dialog->GetContent()->Add<Form>();
		form->MaxLabelWidth = 170.0f;
		form->MaxLabelFraction = 0.6f;
		bool hasConflict = false, needsRestart = false;
		for (const ServerConfigChange& change : changes) {
			String text;
			StringView label;
			const JsonValue& value = _draft.GetValue(change.Name);
			if (const ServerOption* option = ServerOption::Find(change.Name)) {
				label = OptionForm::GetLabel(*option);
				text = OptionForm::DescribeValue(*option, value);
				if (change.Value.IsNull()) {
					// TRANSLATORS: The option was removed from the configuration, {} is the value that is used instead
					text = (option->HasFlag(ServerOptionFlags::Secret) ? String(_x("admin", "Removed")) : _fx("admin", "{} (not set anymore)", text));
				}
				needsRestart |= option->HasFlag(ServerOptionFlags::Restart);
			} else {
				label = (change.Name == ServerConfigDraft::Playlist ? _x("admin", "Playlist") : _x("admin", "Announcements"));
				std::uint32_t count = std::uint32_t(value.IsArray() ? value.Size() : 0);
				text = (change.Name == ServerConfigDraft::Playlist ? _fnx("admin", "{} round", "{} rounds", count, count) : _fnx("admin", "{} message", "{} messages", count, count));
			}
			bool isConflict = _draft.HasConflict(change.Name);
			hasConflict |= isConflict;
			auto* valueLabel = form->AddRow(label)->Add<WrappedLabel>(text, isConflict ? Theme::TextWarning : Theme::Text);
			valueLabel->CenteredVertically = true;
			valueLabel->Flex = 1.0f;
		}
		if (hasConflict) {
			dialog->GetContent()->Add<WrappedLabel>(_x("admin", "Somebody else changed the highlighted ones meanwhile, your changes will replace theirs."), Theme::TextWarning);
		}
		if (needsRestart) {
			dialog->GetContent()->Add<WrappedLabel>(_x("admin", "Some of them are used only after the server is restarted."), Theme::TextWarning);
		}
		for (const ServerConfigChange& change : changes) {
			if (change.Name == ServerConfigDraft::Playlist && !_draft.GetOrigin(change.Name).empty() && change.BaseRevision.empty()) {
				// TRANSLATORS: Notice before the playlist from an included file is written into the main one for the first time
				dialog->GetContent()->Add<WrappedLabel>(_fx("admin", "The playlist comes from {}. The whole of it will be copied into the main file, later changes of the included one won't be used.",
					_draft.GetOrigin(change.Name)), Theme::TextWarning);
			}
		}

		dialog->AddButton(_x("admin", "Apply"), [this, dialogPtr]() {
			dialogPtr->Close();
			Apply();
		}, true);
		dialog->AddButton(_x("admin", "Cancel"), [dialogPtr]() { dialogPtr->Close(); });
		PanelParts::ShowModal(*_surface, Death::move(dialog));
	}

	void AdminPanel::Apply()
	{
		SmallVector<ServerConfigChange, 0> changes;
		_draft.GetChanges(changes);
		String text = ServerConfigChange::ToText(changes);
		Execute(AdminAction(AdminActionType::ChangeConfig, {}, text), _x("admin", "The changes were saved"), [this, changes = Death::move(changes)](StringView output) {
			// The new version is on its way, it wouldn't be known until then what is still changed
			_draft.AcceptChanges(changes);
			_client->OpenPage(_client->GetPage());
			if (output == "round"_s && HasAdminRights(_client->GetRights(), AdminRights::Rounds)) {
				PanelParts::Confirm(*_surface, _x("admin", "Restart the Round?"), _x("admin", "The rules of the running round were changed too. They're used from the next round, or right away if you restart it."),
					_x("admin", "Restart"), [this]() {
						Execute(AdminAction(AdminActionType::RestartRound, {}), _x("admin", "The round was restarted"), {});
					});
			}
		});
	}

	ServerConfigDraft& AdminPanel::GetDraft()
	{
		return _draft;
	}

	const SmallVectorImpl<AdminLevel>* AdminPanel::GetLevels()
	{
		_wantsLevels = true;
		return (_hasLevels ? &_levels : nullptr);
	}

	const SmallVectorImpl<AdminMutator>* AdminPanel::GetMutators()
	{
		if (!_hasMutators && !_isWaitingForMutators) {
			_isWaitingForMutators = true;
			_client->Execute(AdminAction(AdminActionType::GetMutators, {}), [this, alive = std::weak_ptr<bool>(_alive)](AdminActionResult result, StringView output) {
				if (alive.expired()) {
					return;
				}
				_isWaitingForMutators = false;
				// Without an answer, e.g. from an older server, it isn't asked for again in every frame
				_hasMutators = true;
				_mutators.clear();
				if (result == AdminActionResult::Success) {
					AdminMutator::FromText(output, _mutators);
				}
			});
		}
		return (_hasMutators ? &_mutators : nullptr);
	}

	void AdminPanel::UpdateLevels(float timeMult)
	{
		constexpr float RetryInterval = 0.5f * FrameTimer::FramesPerSecond;

		_levelsTime -= timeMult;
		if (!_wantsLevels || _hasLevels || _isWaitingForLevels || _levelsTime > 0.0f) {
			return;
		}
		_isWaitingForLevels = true;
		_areLevelsOutdated = false;
		_levelsTime = RetryInterval;
		_client->Execute(AdminAction(AdminActionType::GetLevels, {}), [this, alive = std::weak_ptr<bool>(_alive)](AdminActionResult result, StringView output) {
			if (alive.expired()) {
				return;
			}
			_isWaitingForLevels = false;
			if (result == AdminActionResult::Success && !_areLevelsOutdated) {
				AdminLevel::FromText(output, _levels);
				_hasLevels = true;
			}
		});
	}

	void AdminPanel::ReloadLevels()
	{
		_hasMutators = false;
		_hasLevels = false;
		_areLevelsOutdated = true;
	}

	void AdminPanel::InstallPack(StringView path)
	{
		_client->InstallPack(path, [this, alive = std::weak_ptr<bool>(_alive)](AdminActionResult result, StringView) {
			if (alive.expired() || result == AdminActionResult::Success) {
				// How far it is and how it ended is shown by the page
				return;
			}
			_surface->ShowToast(result == AdminActionResult::Invalid ? String(_x("admin", "The archive can't be sent to the server")) : DescribeResult(result), StockIcon::Warning);
		});
	}

	void AdminPanel::AddPackToPlaylist(StringView packId)
	{
		for (auto& page : _pages) {
			if (page->GetPage() == AdminPage::Playlist && _client->CanOpenPage(AdminPage::Playlist)) {
				OpenPage(*page);
				page->AddLevelsOfPack(packId);
				break;
			}
		}
	}

	void AdminPanel::SwitchPage(std::int32_t direction)
	{
		std::int32_t count = std::int32_t(_pages.size());
		std::int32_t index = 0;
		for (std::int32_t i = 0; i < count; i++) {
			if (_pages[i].get() == _page) {
				index = i;
			}
		}
		for (std::int32_t i = 0; i < count; i++) {
			index = (index + (direction > 0 ? 1 : count - 1)) % count;
			if (_client->CanOpenPage(_pages[index]->GetPage())) {
				OpenPage(*_pages[index]);
				return;
			}
		}
	}

	void AdminPanel::OnBeginFrame(float timeMult)
	{
		if (!_client->CanOpenPage(AdminPage::Overview)) {
			_isClosed = true;
			return;
		}
		if (_window != nullptr && (_page == nullptr || !_client->CanOpenPage(_page->GetPage()))) {
			// The rights were changed meanwhile, everybody who can open the panel can see the first page
			OpenPage(*_pages[0]);
		}

		if (_window != nullptr && _window->Bounds.W > 0.0f && !_surface->IsOverlayMoved(_window)) {
			// It's placed again when the size of the game window changes
			float scale = _surface->GetScale();
			_unmovedSize = Vector2f(std::round(_window->Bounds.W / scale), std::round(_window->Bounds.H / scale));
			_unmovedPosition = Vector2f(std::round(_window->Bounds.X / scale), std::round(_window->Bounds.Y / scale));
			_isUnmovedDetached = IsDetached();
		}
		if (_isDetached != IsDetached()) {
			// The game window limits the size of the interface only while it's there
			_isDetached = !_isDetached;
			UpdateScale();
		}

		_input->AcceptsGamepad = TakesInput(true);
		_input->Update(timeMult);
		if (_input->TakeActivity()) {
			_client->KeepActive();
		}
		_client->Update();
		UpdateLevels(timeMult);
		if (_draft.GetRevision() != _client->GetConfigRevision()) {
			_draft.Load(_client->GetConfig(), _client->GetConfigRevision());
		}
		if (_snapshotVersion != _client->GetSnapshotVersion()) {
			_snapshotVersion = _client->GetSnapshotVersion();
			if (_page != nullptr && _client->GetSnapshot().Page == _page->GetPage()) {
				_page->OnSnapshot(_client->GetSnapshot());
			}
		}
		UpdateWantedPlayer(timeMult);

		if (_window != nullptr || _surface->HasOverlays() || _wantedPlayer != 0) {
			_idleTime = MessageTime;
		} else {
			// How the last action ended is still shown for a while
			_idleTime -= timeMult;
			if (_idleTime <= 0.0f) {
				_isClosed = true;
			}
		}
	}

	void AdminPanel::UpdateWantedPlayer(float timeMult)
	{
		if (_wantedPlayer == 0) {
			return;
		}
		for (const AdminPlayer& player : _client->GetPlayers()) {
			if (player.PlayerIndex == _wantedPlayer && (player.Flags & AdminPlayer::LeftFlag) == 0) {
				_wantedPlayer = 0;
				PanelParts::ShowPlayerMenu(*this, player, _client->GetTeamCount(), _wantedPlayerPos * _surface->GetScreenSize());
				if (_page != nullptr) {
					_page->SelectPlayer(player.UniquePlayerId);
				}
				return;
			}
		}
		_wantedPlayerTime -= timeMult;
		if (_wantedPlayerTime <= 0.0f) {
			_wantedPlayer = 0;
		}
	}

	void AdminPanel::OnInitializeViewport()
	{
		// Drawn over everything, at the size of the window
		_surface->SetParent(&theApplication().GetRootNode());
		UpdateScale();
	}

	void AdminPanel::UpdateScale()
	{
		Vector2f minSize(MinWidth, MinHeight);
		float largest = (_isDetached ? InterfaceScale::Max : std::max(InterfaceScale::GetLargestFitting(minSize), InterfaceScale::Min));
		_surface->SetScale(_settings.UiScale > 0.0f ? std::min(_settings.UiScale, largest)
			: InterfaceScale::GetAutomatic(Vector2f(DefaultWidth, DefaultHeight)));
	}

	void AdminPanel::ChangeScale(std::int32_t direction)
	{
		float previousScale = _surface->GetScale();
		_settings.UiScale = (direction == 0 ? 0.0f : InterfaceScale::GetNext(previousScale, direction));
		UpdateScale();
		// The window stays at the same pixels, so its position in units changes
		_settings.Position *= previousScale / _surface->GetScale();
		// TRANSLATORS: Message after the size of the interface was changed, {} is number of percents
		_surface->ShowToast(_fx("admin", "Interface size: {}%", std::int32_t(std::round(_surface->GetScale() * 100.0f))));
	}

	void AdminPanel::Execute(AdminAction&& action, StringView successMessage, Function<void(StringView)>&& callback)
	{
		if (!_client->IsLocal() && action.Text.size() > action.GetMaxTextLength()) {
			_surface->ShowToast(_x("admin", "This is too large to be sent to the server"), StockIcon::Warning);
			return;
		}
		_client->Execute(action, [this, alive = std::weak_ptr<bool>(_alive), message = String(successMessage), callback = Death::move(callback)](AdminActionResult result, StringView output) mutable {
			if (alive.expired()) {
				return;
			}
			if (result != AdminActionResult::Success) {
				_surface->ShowToast(DescribeResult(result), StockIcon::Warning);
				return;
			}
			if (!message.empty()) {
				_surface->ShowToast(message, StockIcon::Check);
			}
			if (callback) {
				callback(output);
			}
		});
	}

	String AdminPanel::DescribeResult(AdminActionResult result)
	{
		switch (result) {
			// TRANSLATORS: Messages after an action of an admin that couldn't be done
			case AdminActionResult::NotAllowed: return _x("admin", "You don't have the right to do this");
			case AdminActionResult::NotFound: return _x("admin", "It isn't there anymore");
			case AdminActionResult::Invalid: return _x("admin", "What was entered isn't valid");
			case AdminActionResult::Yourself: return _x("admin", "This would affect you too");
			case AdminActionResult::MoreRights: return _x("admin", "This would affect an admin with rights you don't have");
			case AdminActionResult::AlreadyExists: return _x("admin", "There's already one with this name");
			case AdminActionResult::Conflict: return _x("admin", "Somebody else changed the same thing meanwhile, check it and apply it again");
			case AdminActionResult::InUse: return _x("admin", "One of its levels is being played right now");
			case AdminActionResult::Busy: return _x("admin", "Another level pack is being uploaded, installed or removed");
			case AdminActionResult::Cancelled: return _x("admin", "Another admin cancelled it");
			case AdminActionResult::NotSaved: return _x("admin", "The configuration file can't be changed, the reason is in the log of the server");
			default: return _x("admin", "This isn't possible right now");
		}
	}

	bool AdminPanel::StartSpectating()
	{
		if (!OnStartSpectating || !OnStartSpectating()) {
			return false;
		}
		// Unless it doesn't cover the level
		_isClosed = !IsDetached();
		return true;
	}

	bool AdminPanel::WatchPlayer(std::uint32_t playerActorId)
	{
		// The window stays open, the level can be watched and clicked next to it
		return (OnWatchPlayer && OnWatchPlayer(playerActorId));
	}

	void AdminPanel::MarkPlayer(std::uint32_t playerActorId, bool isMarked)
	{
		if (isMarked) {
			_markedPlayer = playerActorId;
		} else if (_markedPlayer == playerActorId) {
			_markedPlayer = 0;
		}
	}

	void AdminPanel::ShowPlayerMenu(std::uint32_t playerActorId, Vector2f pos)
	{
		_wantedPlayer = playerActorId;
		_wantedPlayerPos = pos;
		_wantedPlayerTime = MessageTime;
	}

	void AdminPanel::LogOut()
	{
		if (!_client->IsLocal()) {
			_client->LogOut();
			_isClosed = true;
		}
	}

	void AdminPanel::LoadSettings()
	{
		JsonDocument doc;
		if (Utils::JsonFile::Read(GetSettingsPath(), doc, 64 * 1024, "Settings of the administration panel"_s) != Utils::JsonFile::ReadResult::Ok) {
			return;
		}
		auto read = [&doc](StringView name, float minValue, float maxValue, float& value) {
			double number;
			if (!doc[name].TryGet(number) || !(number >= minValue && number <= maxValue)) {
				return false;
			}
			value = float(number);
			return true;
		};
		read("UiScale"_s, 0.0f, InterfaceScale::Max, _settings.UiScale);
		read("Width"_s, MinWidth, 10000.0f, _settings.Size.X);
		read("Height"_s, MinHeight, 10000.0f, _settings.Size.Y);
		_settings.HasPosition = (read("X"_s, -10000.0f, 10000.0f, _settings.Position.X) && read("Y"_s, -10000.0f, 10000.0f, _settings.Position.Y));
		_settings.IsDetached = (_settings.HasPosition && doc["Detached"_s].AsBool());
		_savedSettings = _settings;
	}

	void AdminPanel::SaveSettings()
	{
		// A window that the user didn't move is where it was the next time too, or centered, whatever the size of the screen is
		// then, also one that was out of the game window before the game was in fullscreen
		if (_window != nullptr && _window->Bounds.W > 0.0f && _surface->IsOverlayMoved(_window)) {
			float scale = _surface->GetScale();
			Vector2f size(std::round(_window->Bounds.W / scale), std::round(_window->Bounds.H / scale));
			Vector2f position(std::round(_window->Bounds.X / scale), std::round(_window->Bounds.Y / scale));
			// Not if its title or edge was only clicked
			if (size != _unmovedSize || position != _unmovedPosition || IsDetached() != _isUnmovedDetached) {
				_settings.Size = size;
				_settings.Position = position;
				_settings.HasPosition = true;
				_settings.IsDetached = IsDetached();
			}
		}
		if (_settings == _savedSettings) {
			// Writing takes a while, the game would stop for a moment every time the panel is closed
			return;
		}

		JsonValue doc = JsonValue::MakeObject();
		doc.Set("UiScale"_s, _settings.UiScale);
		if (_settings.HasPosition) {
			doc.Set("Width"_s, _settings.Size.X);
			doc.Set("Height"_s, _settings.Size.Y);
			doc.Set("X"_s, _settings.Position.X);
			doc.Set("Y"_s, _settings.Position.Y);
			doc.Set("Detached"_s, _settings.IsDetached);
		}
		Utils::JsonFile::Write(GetSettingsPath(), doc);
	}
}

#endif
