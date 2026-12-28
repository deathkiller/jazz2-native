#include "IPanelPage.h"

#if defined(WITH_ADMIN_PANEL)

#include "../../Multiplayer/AccessEntry.h"
#include "../../Multiplayer/MpLevelHandler.h"
#include "../../Multiplayer/Teams.h"

#include "../../../nCine/Application.h"
#include "../../../nCine/Input/IInputManager.h"

#include <cmath>

#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Core/I18n.h>
#include <IO/FileSystem.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::UI::Administration
{
	void PanelParts::ShowModal(Surface& surface, std::unique_ptr<Dialog>&& dialog, Element* focus)
	{
		dialog->MinScreenWidthFraction = 1.0f;
		dialog->MaxStretchedWidth = 300.0f;

		OverlayOptions options;
		options.Centered = true;
		options.Modal = true;
		options.CloseOnOutsideClick = false;
		surface.PushOverlay(Death::move(dialog), Death::move(options));
		if (focus != nullptr) {
			surface.SetFocus(focus);
			if (TextBox* textBox = runtime_cast<TextBox>(focus)) {
				textBox->BeginEdit();
			}
		}
	}

	void PanelParts::Confirm(Surface& surface, StringView title, StringView text, StringView confirmText, Function<void()>&& callback)
	{
		MessageDialog::Show(surface, title, text, { confirmText, _x("admin", "Cancel") }, [callback = Death::move(callback)](std::int32_t index) mutable {
			if (index == 0) {
				callback();
			}
		});
	}

	void PanelParts::AddDuration(Form& form, const std::shared_ptr<std::int64_t>& durationSecs, bool endsWithServer, std::int64_t secsLeft)
	{
		constexpr std::int64_t Minute = 60, Hour = 60 * Minute, Day = 24 * Hour;
		static constexpr std::int64_t Durations[] = { 10 * Minute, 30 * Minute, 2 * Hour, 12 * Hour, 1 * Day, 3 * Day, 7 * Day, 30 * Day, 365 * Day };

		bool canKeep = (*durationSecs == AdminEntryEdit::KeepDuration);
		auto describe = [endsWithServer, secsLeft](std::int64_t secs) {
			if (secs == AdminEntryEdit::KeepDuration) {
				// TRANSLATORS: Choice of how long a ban or a mute lasts that doesn't change it, {} is time (e.g. "1d 5h")
				return (secsLeft > 0 ? _fx("admin", "Unchanged - {} left", DurationToString(TimeSpan::FromSeconds(secsLeft))) : String(_x("admin", "Unchanged")));
			}
			if (secs != 0) {
				return DurationToString(TimeSpan::FromSeconds(secs));
			}
			// TRANSLATORS: Choices of how long a mute or a ban lasts in the administration panel
			return String(endsWithServer ? _x("admin", "Until the server is stopped") : _x("admin", "Forever"));
		};
		// TRANSLATORS: Label of how long a ban or a mute lasts
		auto* row = form.AddRow(_x("admin", "Duration"));
		auto* dropdown = row->Add<Dropdown>([durationSecs, describe]() { return describe(*durationSecs); },
			[durationSecs, describe, canKeep](SmallVectorImpl<MenuEntry>& entries) {
				auto add = [&](std::int64_t secs) {
					MenuEntry entry;
					entry.Label = describe(secs);
					entry.Execute = [durationSecs, secs]() { *durationSecs = secs; };
					entry.IsChecked = [durationSecs, secs]() { return (*durationSecs == secs); };
					entries.push_back(Death::move(entry));
				};
				if (canKeep) {
					add(AdminEntryEdit::KeepDuration);
				}
				for (std::int64_t secs : Durations) {
					add(secs);
				}
				add(0);
			});
		dropdown->Flex = 1.0f;
	}

	void PanelParts::DrawTwoLineRow(Painter& painter, const Rectf& row, bool picked, float hover, Rectf& upper, Rectf& lower)
	{
		if (picked) {
			painter.RoundRect(row, Theme::Selection);
		} else if (hover > 0.0f) {
			Colorf color = Theme::Hover;
			color.A *= hover;
			painter.RoundRect(row, color);
		}

		float padding = painter.Px(Theme::Padding);
		float inset = painter.Px(2.0f);
		float half = std::round((row.H - inset * 2.0f) * 0.5f);
		upper = Rectf(row.X + padding, row.Y + inset, row.W - padding * 2.0f, half);
		lower = Rectf(upper.X, upper.Y + half, upper.W, row.H - inset * 2.0f - half);
	}

	void PanelParts::DrawRightText(Painter& painter, Rectf& row, StringView text, const Colorf& color)
	{
		if (!text.empty()) {
			painter.TextInRect(text, row, color, Alignment::Right);
			row.W = std::max(row.W - painter.MeasureText(text) - painter.Px(Theme::Padding * 2.0f), 0.0f);
		}
	}

	bool PanelParts::MatchesFilter(StringView text, StringView filter)
	{
		String lowercaseText = StringUtils::lowercase(text);
		String lowercaseFilter = StringUtils::lowercase(filter);
		StringView rest = lowercaseFilter;
		while (!rest.empty()) {
			auto parts = rest.partition(' ');
			if (!parts[0].empty() && !lowercaseText.contains(parts[0])) {
				return false;
			}
			rest = parts[2];
		}
		return true;
	}

	VirtualList* PanelParts::AddList(Stack& content, bool followsEnd)
	{
		auto* scroll = content.Add<ScrollView>();
		scroll->Flex = 1.0f;
		scroll->FollowEnd = followsEnd;
		return scroll->SetContent<VirtualList>();
	}

	bool PanelParts::CanChangeConfig(IPanelContext& context)
	{
		return HasAdminRights(context.GetClient().GetRights(), AdminRights::Config);
	}

	void PanelParts::AddIncludeNotice(IPanelContext& context, Stack& content)
	{
		IPanelContext* c = &context;
		auto* notice = content.Add<WrappedLabel>(StringView(), Theme::TextDim);
		notice->IsVisibleFunc = [c]() { return !c->GetDraft().GetIncludedFiles().empty(); };
		notice->TextFunc = [c]() {
			String files;
			for (const String& path : c->GetDraft().GetIncludedFiles()) {
				files = (files.empty() ? path : String(files + ", "_s + path));
			}
			// TRANSLATORS: Notice in the administration panel, {} are names of files, keep $include as it is
			return _fx("admin", "The configuration includes {} by $include. These files are never changed here, what you change is written into the main one and has priority.", files);
		};
	}

	String PanelParts::DescribeRound(std::uint8_t state, std::uint32_t secsLeft)
	{
		using LevelState = MpLevelHandler::LevelState;

		StringView description;
		switch (LevelState(state)) {
			// TRANSLATORS: States of the round in the administration panel
			case LevelState::PreGame: description = _x("admin", "Begins soon"); break;
			case LevelState::WaitingForMinPlayers: description = _x("admin", "Waiting for more players"); break;
			case LevelState::Countdown3:
			case LevelState::Countdown2:
			case LevelState::Countdown1: description = _x("admin", "Countdown"); break;
			case LevelState::Running: description = _x("admin", "Running"); break;
			case LevelState::Ending:
			case LevelState::Ended: description = _x("admin", "Ended"); break;
			default: description = _x("admin", "Loading"); break;
		}
		// TRANSLATORS: State of the round, first {} is the state, second {} is the time left (e.g. "1m 30s")
		return (secsLeft != 0 ? _fx("admin", "{} - {} left", description, DurationToString(TimeSpan::FromSeconds(secsLeft))) : String(description));
	}

	bool PanelParts::IsConnected(const AdminPlayer& player)
	{
		return (!player.UniquePlayerId.empty() && (player.Flags & AdminPlayer::LeftFlag) == 0);
	}

	void PanelParts::ToggleMute(IPanelContext& context, const AdminPlayer& player)
	{
		if ((player.Flags & AdminPlayer::MutedFlag) != 0) {
			context.Execute(AdminAction(AdminActionType::Unmute, player.UniquePlayerId), _x("admin", "The player can write messages again"));
		} else {
			AskMute(context, player.UniquePlayerId, player.Name);
		}
	}

	void PanelParts::AskKick(IPanelContext& context, const AdminPlayer& player)
	{
		// TRANSLATORS: Question in a window, {} is player name
		Confirm(context.GetSurface(), _x("admin", "Kick"), _fx("admin", "Disconnect \"{}\" from the server? They can come back right away.", player.Name),
			_x("admin", "Kick"), [c = &context, id = player.UniquePlayerId]() {
				c->Execute(AdminAction(AdminActionType::Kick, id), _x("admin", "The player was kicked"));
			});
	}

	void PanelParts::ShowPlayerMenu(IPanelContext& context, const AdminPlayer& player, std::uint8_t teamCount, Vector2f pos)
	{
		IPanelContext* c = &context;
		AdminRights rights = context.GetClient().GetRights();
		// The player who runs the server has none, only watching is possible then
		bool hasId = !player.UniquePlayerId.empty();
		bool isConnected = ((player.Flags & AdminPlayer::LeftFlag) == 0);
		bool isPlaying = (isConnected && player.PlayerIndex != 0 && (player.Flags & AdminPlayer::SpectatorFlag) == 0);
		SmallVector<MenuEntry, 0> entries;
		auto add = [&entries](StringView label, bool isEnabled, Function<void()>&& execute) -> MenuEntry& {
			MenuEntry& entry = entries.emplace_back();
			entry.Label = label;
			entry.Execute = Death::move(execute);
			entry.IsEnabled = [isEnabled]() { return isEnabled; };
			return entry;
		};

		// TRANSLATORS: Item in the menu of a player in the administration panel, the admin spectates and follows the player then
		add(_x("admin", "Watch"), isPlaying, [c, player]() {
			if (!c->WatchPlayer(player.PlayerIndex)) {
				c->GetSurface().ShowToast(_x("admin", "This isn't possible right now"), StockIcon::Warning);
			}
		});
		// TRANSLATORS: Items in the menu of a player in the administration panel
		if (HasAdminRights(rights, AdminRights::Players)) {
			add(_x("admin", "Message..."), hasId && isConnected, [c, player]() { AskMessage(*c, player.UniquePlayerId, player.Name); });
			add((player.Flags & AdminPlayer::MutedFlag) != 0 ? _x("admin", "Unmute") : _x("admin", "Mute..."), hasId, [c, player]() { ToggleMute(*c, player); });
			if (teamCount != 0) {
				MenuEntry& team = add(_x("admin", "Move to Team"), hasId && isConnected && player.PlayerIndex != 0, {});
				team.Submenu = [c, player, teamCount](SmallVectorImpl<MenuEntry>& teamEntries) {
					for (std::uint8_t i = 0; i < teamCount; i++) {
						MenuEntry entry;
						entry.Label = GetTeamName(i);
						entry.IsChecked = [player, i]() { return (player.Team == i); };
						entry.Execute = [c, player, i]() {
							c->Execute(AdminAction(AdminActionType::SetTeam, player.UniquePlayerId, {}, 0, i), _x("admin", "The player was moved"));
						};
						teamEntries.push_back(Death::move(entry));
					}
				};
			}
			entries.push_back(MenuEntry::Separator());
			add(_x("admin", "Focus All Spectators"), hasId && isPlaying, [c, player]() {
				c->Execute(AdminAction(AdminActionType::FocusSpectators, player.UniquePlayerId), _x("admin", "All spectators watch the player now"));
			});
			add(_x("admin", "Release Spectators"), true, [c]() {
				c->Execute(AdminAction(AdminActionType::FocusSpectators, {}), _x("admin", "Spectators can watch whomever they want"));
			});
			entries.push_back(MenuEntry::Separator());
			add(_x("admin", "Kill"), hasId && isPlaying, [c, player]() {
				c->Execute(AdminAction(AdminActionType::Kill, player.UniquePlayerId), _x("admin", "The player was killed"));
			});
			add(_x("admin", "Kick"), hasId && isConnected, [c, player]() { AskKick(*c, player); });
		}
		if (HasAdminRights(rights, AdminRights::Bans)) {
			add(_x("admin", "Ban..."), hasId, [c, player]() { AskBan(*c, player.UniquePlayerId, player.Name, player.Address); });
		}
		if (player.Rights != AdminRights::None && rights == AdminRights::All) {
			add(_x("admin", "Log Out as Admin"), hasId && isConnected, [c, player]() {
				c->Execute(AdminAction(AdminActionType::LogOutAdmin, player.UniquePlayerId), _x("admin", "The player isn't an admin anymore"));
			});
		}
		if (hasId) {
			entries.push_back(MenuEntry::Separator());
			add(_x("admin", "Copy ID"), true, [player]() { theApplication().GetInputManager().SetClipboardText(player.UniquePlayerId); });
			if (!player.Address.empty()) {
				add(_x("admin", "Copy Address"), true, [player]() { theApplication().GetInputManager().SetClipboardText(player.Address); });
			}
		}
		std::uint32_t playerIndex = player.PlayerIndex;
		context.MarkPlayer(playerIndex, true);
		PopupMenu::Show(context.GetSurface(), Death::move(entries), pos, [c, playerIndex]() { c->MarkPlayer(playerIndex, false); });
	}

	void PanelParts::AskMessage(IPanelContext& context, StringView uniquePlayerId, StringView playerName)
	{
		// TRANSLATORS: Title of a window, {} is player name
		auto dialog = std::make_unique<Dialog>(_fx("admin", "Message for \"{}\"", playerName));
		Dialog* dialogPtr = dialog.get();
		auto* textBox = dialog->GetContent()->Add<TextBox>();
		textBox->MaxLength = std::int32_t(AdminAction::MaxTextLength);
		// TRANSLATORS: Hint in an empty box
		textBox->Placeholder = _x("admin", "Only this player will see it");

		IPanelContext* c = &context;
		dialog->AddButton(_x("admin", "Send"), [c, dialogPtr, textBox, id = String(uniquePlayerId)]() {
			String text = textBox->Text.trimmed();
			if (!text.empty()) {
				dialogPtr->Close();
				c->Execute(AdminAction(AdminActionType::Message, id, text), _x("admin", "The message was sent"));
			}
		}, true);
		dialog->AddButton(_x("admin", "Cancel"), [dialogPtr]() { dialogPtr->Close(); });
		ShowModal(context.GetSurface(), Death::move(dialog), textBox);
	}

	void PanelParts::AskMute(IPanelContext& context, StringView uniquePlayerId, StringView playerName)
	{
		// TRANSLATORS: Title of a window, {} is player name
		auto dialog = std::make_unique<Dialog>(_fx("admin", "Mute \"{}\"", playerName));
		Dialog* dialogPtr = dialog.get();
		auto* form = dialog->GetContent()->Add<Form>();
		auto durationSecs = std::make_shared<std::int64_t>(30 * 60);
		AddDuration(*form, durationSecs, true);
		// TRANSLATORS: Label of the reason of a ban or a mute
		auto* reason = form->AddRow(_x("admin", "Reason"))->Add<TextBox>();
		reason->Flex = 1.0f;
		reason->MaxLength = std::int32_t(AdminAction::MaxTextLength);
		reason->Placeholder = _x("admin", "The player will see it");

		IPanelContext* c = &context;
		// TRANSLATORS: Button, the player can't write messages then
		dialog->AddButton(_x("admin", "Mute"), [c, dialogPtr, reason, durationSecs, id = String(uniquePlayerId)]() {
			String text = reason->Text.trimmed();
			dialogPtr->Close();
			c->Execute(AdminAction(AdminActionType::Mute, id, text, *durationSecs), _x("admin", "The player was muted"));
		}, true);
		dialog->AddButton(_x("admin", "Cancel"), [dialogPtr]() { dialogPtr->Close(); });
		ShowModal(context.GetSurface(), Death::move(dialog), reason);
	}

	void PanelParts::AskBan(IPanelContext& context, StringView uniquePlayerId, StringView playerName, StringView address)
	{
		enum class Scope {
			Player,
			Address,
			Both
		};

		// TRANSLATORS: Title of a window, {} is player name
		auto dialog = std::make_unique<Dialog>(_fx("admin", "Ban \"{}\"", playerName));
		Dialog* dialogPtr = dialog.get();
		auto* form = dialog->GetContent()->Add<Form>();
		auto scope = std::make_shared<Scope>(Scope::Player);

		// An IPv6 player can choose any address of its network, so the whole network is offered
		IpAddress parsedAddress;
		String range = (IpAddress::TryParse(address, parsedAddress) ? AddressRange::GetSuggestedRange(parsedAddress) : String());
		if (!range.empty()) {
			auto describe = [](Scope value) -> StringView {
				switch (value) {
					// TRANSLATORS: Choices of what is banned
					case Scope::Player: return _x("admin", "Player");
					case Scope::Address: return _x("admin", "Address");
					default: return _x("admin", "Player and address");
				}
			};
			// TRANSLATORS: Label of what is banned, the player or the address
			auto* dropdown = form->AddRow(_x("admin", "What"))->Add<Dropdown>([scope, describe]() { return String(describe(*scope)); },
				[scope, describe](SmallVectorImpl<MenuEntry>& entries) {
					for (Scope value : { Scope::Player, Scope::Address, Scope::Both }) {
						MenuEntry entry;
						entry.Label = describe(value);
						entry.Execute = [scope, value]() { *scope = value; };
						entry.IsChecked = [scope, value]() { return (*scope == value); };
						entries.push_back(Death::move(entry));
					}
				});
			dropdown->Flex = 1.0f;
			auto* rangeRow = form->AddRow(_x("admin", "Address"));
			rangeRow->Add<Label>(range, Theme::TextDim);
		}

		auto durationSecs = std::make_shared<std::int64_t>(24 * 60 * 60);
		AddDuration(*form, durationSecs, false);
		auto* reason = form->AddRow(_x("admin", "Reason"))->Add<TextBox>();
		reason->Flex = 1.0f;
		reason->MaxLength = std::int32_t(AdminAction::MaxTextLength);

		IPanelContext* c = &context;
		// TRANSLATORS: Button, the player is disconnected and can't come back
		dialog->AddButton(_x("admin", "Ban"), [c, dialogPtr, reason, scope, durationSecs, range, id = String(uniquePlayerId), name = String(playerName)]() {
			String text = reason->Text.trimmed();
			Scope what = *scope;
			std::int64_t secs = *durationSecs;
			String addressToBan = range;
			dialogPtr->Close();
			if (what != Scope::Address) {
				c->Execute(AdminAction(AdminActionType::BanPlayer, id, text, secs), _x("admin", "The player was banned"));
			}
			if (what != Scope::Player) {
				// Who it was is not known from the address alone later
				c->Execute(AdminAction(AdminActionType::BanAddress, addressToBan, text.empty() ? name : text, secs), _x("admin", "The address was banned"));
			}
		}, true);
		dialog->AddButton(_x("admin", "Cancel"), [dialogPtr]() { dialogPtr->Close(); });
		ShowModal(context.GetSurface(), Death::move(dialog), reason);
	}
}

#endif
