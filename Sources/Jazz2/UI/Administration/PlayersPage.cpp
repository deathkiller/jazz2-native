#include "IPanelPage.h"

#if defined(WITH_ADMIN_PANEL)

#include "../../Multiplayer/AccessEntry.h"
#include "../../Multiplayer/Teams.h"

#include <cmath>

#include <Containers/StringConcatenable.h>
#include <Core/I18n.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::UI::Administration
{
	namespace
	{
		class PlayersPage : public IPanelPage
		{
		public:
			explicit PlayersPage(IPanelContext& context)
				: _context(context), _teamCount(0), _list(nullptr)
			{
			}

			AdminPage GetPage() const override {
				return AdminPage::Players;
			}

			StringView GetTitle() const override {
				// TRANSLATORS: Page of the administration panel
				return _x("admin", "Players");
			}

			void Create(Stack& content) override
			{
				auto* search = content.Add<TextBox>(_filter);
				// TRANSLATORS: Hint in the empty box above the list of players
				search->Placeholder = _x("admin", "Search by name, ID or address");
				search->OnChanged = [this](StringView text) {
					_filter = text;
					Filter();
				};

				_list = PanelParts::AddList(content);
				_list->RowHeight = PanelParts::TwoLineRowHeight;
				_list->EmptyText = _x("admin", "Nobody is here");
				_list->CountFunc = [this]() { return std::int32_t(_players.size()); };
				_list->RowText = [this](std::int32_t index) { return (IsValid(index) ? _players[index].Name : String()); };
				_list->DrawRow = [this](Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover) { DrawRow(painter, index, row, picked, hover); };
				_list->OnSelectionChanged = [this](std::int32_t index) { _selectedKey = (IsValid(index) ? GetKey(_players[index]) : String()); };
				_list->OnActivated = [this](std::int32_t index) {
					// Chosen by a key, so it's shown at the row, the pointer can be anywhere
					float rowHeight = std::round(PanelParts::TwoLineRowHeight * _context.GetSurface().GetScale());
					ShowMenu(index, Vector2f(_list->Bounds.X + _list->Bounds.W * 0.3f, _list->Bounds.Y + (index + 0.5f) * rowHeight));
				};
				_list->OnContextMenu = [this](std::int32_t index, Vector2f pos) { ShowMenu(index, pos); };

				auto canChange = [this]() { return HasAdminRights(_context.GetClient().GetRights(), AdminRights::Players); };
				auto* buttons = content.Add<WrapStack>(Theme::Spacing);
				auto* message = AddButton(*buttons, _x("admin", "Message..."), [](const AdminPlayer& player) { return PanelParts::IsConnected(player); }, [this](const AdminPlayer& player) {
					PanelParts::AskMessage(_context, player.UniquePlayerId, player.Name);
				});
				message->IsVisibleFunc = canChange;
				auto* mute = AddButton(*buttons, _x("admin", "Mute..."), [](const AdminPlayer& player) { return !player.UniquePlayerId.empty(); }, [this](const AdminPlayer& player) {
					PanelParts::ToggleMute(_context, player);
				});
				mute->IsCheckedFunc = [this]() {
					const AdminPlayer* player = GetSelected();
					return (player != nullptr && (player->Flags & AdminPlayer::MutedFlag) != 0);
				};
				mute->IsVisibleFunc = canChange;
				auto* kick = AddButton(*buttons, _x("admin", "Kick"), [](const AdminPlayer& player) { return PanelParts::IsConnected(player); }, [this](const AdminPlayer& player) { PanelParts::AskKick(_context, player); });
				kick->IsVisibleFunc = canChange;
				auto* ban = AddButton(*buttons, _x("admin", "Ban..."), [](const AdminPlayer& player) { return !player.UniquePlayerId.empty(); }, [this](const AdminPlayer& player) {
					PanelParts::AskBan(_context, player.UniquePlayerId, player.Name, player.Address);
				});
				ban->IsVisibleFunc = [this]() { return CanBan(); };
				auto* more = AddButton(*buttons, _x("admin", "More"), [](const AdminPlayer& player) { return !player.UniquePlayerId.empty(); }, {});
				more->Icon = StockIcon::ChevronDown;
				more->OnClick = [this, more]() { ShowMenu(_list->GetSelected(), Vector2f(more->Bounds.X, more->Bounds.Y + more->Bounds.H)); };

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
				_all.assign(snapshot.Players.begin(), snapshot.Players.end());
				_teamCount = snapshot.TeamCount;
				Filter();
			}

			void SelectPlayer(StringView uniquePlayerId) override
			{
				_selectedKey = uniquePlayerId;
				_filter = {};
				Filter();
			}
		private:
			IPanelContext& _context;
			SmallVector<AdminPlayer, 0> _all;
			SmallVector<AdminPlayer, 0> _players;
			std::uint8_t _teamCount;
			String _filter;
			// The list changes all the time, the picked player stays picked wherever it is
			String _selectedKey;
			VirtualList* _list;

			static String GetKey(const AdminPlayer& player) {
				return (player.UniquePlayerId.empty() ? String("local:"_s + player.Name) : player.UniquePlayerId);
			}

			bool IsValid(std::int32_t index) const {
				return (index >= 0 && index < std::int32_t(_players.size()));
			}

			bool CanBan() const {
				return HasAdminRights(_context.GetClient().GetRights(), AdminRights::Bans);
			}

			const AdminPlayer* GetSelected() const {
				std::int32_t index = (_list != nullptr ? _list->GetSelected() : -1);
				return (IsValid(index) ? &_players[index] : nullptr);
			}

			Button* AddButton(Stack& buttons, StringView text, Function<bool(const AdminPlayer&)>&& isEnabled, Function<void(const AdminPlayer&)>&& onClick)
			{
				auto* button = buttons.Add<Button>(text, StockIcon::None, [this, onClick = Death::move(onClick)]() mutable {
					if (const AdminPlayer* player = GetSelected()) {
						// The list can be replaced while a window is open
						AdminPlayer copy = *player;
						onClick(copy);
					}
				});
				button->IsEnabledFunc = [this, isEnabled = Death::move(isEnabled)]() mutable {
					const AdminPlayer* player = GetSelected();
					return (player != nullptr && isEnabled(*player));
				};
				return button;
			}

			void Filter()
			{
				_players.clear();
				std::int32_t selected = -1;
				for (const AdminPlayer& player : _all) {
					if (!_filter.empty() && !PanelParts::MatchesFilter(String(player.Name + " "_s + player.UniquePlayerId + " "_s + player.Address), _filter)) {
						continue;
					}
					if (!_selectedKey.empty() && GetKey(player) == _selectedKey) {
						selected = std::int32_t(_players.size());
					}
					_players.push_back(player);
				}
				if (_list != nullptr) {
					_list->SetSelected(selected, false);
				}
			}

			void ShowMenu(std::int32_t index, Vector2f pos)
			{
				if (IsValid(index)) {
					PanelParts::ShowPlayerMenu(_context, _players[index], _teamCount, pos);
				}
			}
			void DrawRow(Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover)
			{
				if (!IsValid(index)) {
					return;
				}
				const AdminPlayer& player = _players[index];
				bool hasLeft = (player.Flags & AdminPlayer::LeftFlag) != 0;
				Rectf upper, lower;
				PanelParts::DrawTwoLineRow(painter, row, picked, hover, upper, lower);

				float padding = painter.Px(Theme::Padding);
				painter.PushClip(row);

				// Upper line: number, name and what is remarkable about the player, the ping at the right
				String right;
				if (hasLeft) {
					// TRANSLATORS: When a player left the server, {} is time (e.g. "5m 10s")
					right = _fx("admin", "Left {} ago", DurationToString(TimeSpan::FromSeconds(player.LeftSecs)));
				} else if ((player.Flags & AdminPlayer::LocalFlag) != 0) {
					// TRANSLATORS: Mark of the player who runs the server
					right = _x("admin", "This server");
				} else {
					right = format("{} ms", player.PingMs);
				}
				PanelParts::DrawRightText(painter, upper, right, Theme::TextDim);
				painter.PushClip(upper);
				String title = (player.PlayerIndex != 0 ? format("#{} {}", player.PlayerIndex, player.Name) : player.Name);
				painter.TextInRect(title, upper, hasLeft ? Theme::TextDim : Theme::Text);
				float x = upper.X + painter.MeasureText(title) + padding * 2.0f;
				auto addMark = [&](StringView text, const Colorf& color) {
					painter.TextInRect(text, Rectf(x, upper.Y, std::max<float>(upper.X + upper.W - x, 0.0f), upper.H), color);
					x += painter.MeasureText(text) + padding * 2.0f;
				};
				// TRANSLATORS: Marks next to a name in the list of players, keep them short
				if ((player.Rights & ~AdminRights::ReadOnly) != AdminRights::None) addMark(_x("admin", "Admin"), Theme::TextAccent);
				else if (player.Rights != AdminRights::None) addMark(_x("admin", "Observer"), Theme::TextAccent);
				if ((player.Flags & AdminPlayer::MutedFlag) != 0) addMark(_x("admin", "Muted"), Theme::TextWarning);
				if (player.SuspicionPercent >= 50) addMark(_fx("admin", "Suspicious {}%", player.SuspicionPercent), Theme::TextDanger);

				painter.PopClip();

				// Lower line: the state in the game, and how to find the player again
				String state;
				auto append = [&state](StringView text) {
					state = (state.empty() ? String(text) : String(state + " - "_s + text));
				};
				if (!hasLeft) {
					if ((player.Flags & AdminPlayer::LoadingFlag) != 0) {
						append(_x("admin", "Loading"));
					} else if ((player.Flags & AdminPlayer::SpectatorFlag) != 0) {
						append(_x("admin", "Spectating"));
					} else {
						if (player.Team != UINT8_MAX) {
							append(GetTeamName(player.Team));
						}
						// TRANSLATORS: Statistics of a player, {} are kills, deaths and points
						append(_fx("admin", "{} / {}, {} points", player.Kills, player.Deaths, player.Points));
					}
					if (player.IdleSecs >= 30) {
						// TRANSLATORS: How long a player did nothing, {} is time (e.g. "5m 10s")
						append(_fx("admin", "idle {}", DurationToString(TimeSpan::FromSeconds(player.IdleSecs))));
					}
				}
				if (!player.Address.empty()) {
					append(player.Address);
				}
				if (!player.UniquePlayerId.empty()) {
					append(player.UniquePlayerId);
				}
				painter.TextInRect(state, lower, Theme::TextDim);
				painter.PopClip();
			}
		};
	}

	std::unique_ptr<IPanelPage> CreatePlayersPage(IPanelContext& context)
	{
		return std::make_unique<PlayersPage>(context);
	}
}

#endif
