#include "AdminCommands.h"

#if defined(WITH_MULTIPLAYER)

#include "MpLevelHandler.h"
#include "NetworkManager.h"
#include "../Actors/Multiplayer/MpPlayer.h"
#include "../../nCine/Base/Algorithms.h"

#if defined(WITH_LEVEL_PACKS)
#	include "LevelPackTasks.h"
#	include "../LevelPacks/LevelPackLibrary.h"
#endif

#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::Multiplayer
{
	namespace
	{
		// Returns the arguments if the line is the command
		bool TryTakeCommand(StringView line, StringView command, StringView& args)
		{
			if (!line.hasPrefix(command) || (line.size() > command.size() && line[command.size()] != ' ')) {
				return false;
			}
			args = line.exceptPrefix(command.size()).trimmed();
			return true;
		}

		String DescribeEntry(const AccessEntry& entry)
		{
			String result;
			if (!entry.Name.empty()) {
				result = String(" - "_s + entry.Name);
			}
			if (entry.Until.IsValid()) {
				result = String(result + " - "_s + DurationToString(entry.Until - DateTime::UtcNow()) + " left"_s);
			}
			if (!entry.Reason.empty()) {
				result = String(result + " - "_s + entry.Reason);
			}
			if (!entry.By.empty()) {
				result = String(result + " (by "_s + entry.By + ")"_s);
			}
			return result;
		}

		String DescribeTime(const AccessEntry& entry)
		{
			return (entry.Until.IsValid() ? String("for "_s + DurationToString(entry.Until - DateTime::UtcNow())) : String("without a time limit"_s));
		}
	}

	AdminCommands::AdminCommands(MpLevelHandler& levelHandler, NetworkManager& networkManager, const Peer& peer, const AdminActor& actor)
		: _levelHandler(levelHandler), _networkManager(networkManager), _peer(peer), _actor(actor)
	{
	}

	bool AdminCommands::Process(StringView line)
	{
		StringView args;
		if (TryTakeCommand(line, "/ban"_s, args)) {
			if (IsAllowed(AdminRights::Bans)) {
				ProcessBan(args);
			}
		} else if (TryTakeCommand(line, "/unban"_s, args)) {
			if (IsAllowed(AdminRights::Bans)) {
				ProcessUnban(args);
			}
		} else if (TryTakeCommand(line, "/bans"_s, args)) {
			if (IsAllowed(AdminRights::Bans)) {
				ProcessBanList();
			}
		} else if (TryTakeCommand(line, "/mute"_s, args)) {
			if (IsAllowed(AdminRights::Players)) {
				ProcessMute(args);
			}
		} else if (TryTakeCommand(line, "/unmute"_s, args)) {
			if (IsAllowed(AdminRights::Players)) {
				ProcessUnmute(args);
			}
		} else if (TryTakeCommand(line, "/msg"_s, args)) {
			if (IsAllowed(AdminRights::Players)) {
				ProcessMessage(args);
			}
		} else if (TryTakeCommand(line, "/announce"_s, args)) {
			if (IsAllowed(AdminRights::Players)) {
				ProcessAnnounce(args);
			}
#if defined(WITH_LEVEL_PACKS)
		} else if (TryTakeCommand(line, "/packs"_s, args)) {
			if (IsAllowed(AdminRights::Packs)) {
				ProcessPacks(args);
			}
#endif
		} else {
			return false;
		}
		return true;
	}

	bool AdminCommands::IsAllowed(AdminRights required)
	{
		if (HasAdminRights(_actor.Rights, required)) {
			return true;
		}
		_levelHandler.SendMessage(_peer, UI::MessageLevel::Warning, ServerMessage(ServerMessageType::CommandNotAllowed));
		return false;
	}

	void AdminCommands::Reply(UI::MessageLevel level, StringView message)
	{
		_levelHandler.SendMessage(_peer, level, message);
	}

	void AdminCommands::ReplyResult(AccessResult result, StringView successMessage)
	{
		switch (result) {
			case AccessResult::Success: Reply(UI::MessageLevel::Confirm, successMessage); break;
			case AccessResult::InvalidAddress: Reply(UI::MessageLevel::Error, "This isn't an address, nor a range like 203.0.113.0/24 or 198.51.100.10-198.51.100.60"_s); break;
			case AccessResult::Yourself: Reply(UI::MessageLevel::Error, "This would affect you too"_s); break;
			case AccessResult::MoreRights: Reply(UI::MessageLevel::Error, "This would affect an admin with rights you don't have"_s); break;
			case AccessResult::NotFound: Reply(UI::MessageLevel::Error, "Nothing like that was found"_s); break;
			case AccessResult::NotSaved: Reply(UI::MessageLevel::Error, "The configuration file can't be changed, the reason is in the log"_s); break;
		}
	}

	bool AdminCommands::TryTakeTarget(StringView& args, Target& target)
	{
		auto peers = _networkManager.GetPeers();
		auto fromPeer = [this](const PeerDescriptor& peerDesc) {
			Target result;
			result.Name = peerDesc.PlayerName;
			result.UniquePlayerId = ServerAdministration::GetPlayerId(peerDesc);
			result.Address = peerDesc.RemoteAddress;
			result.RemotePeer = peerDesc.RemotePeer;
			result.IsConnected = true;
			return result;
		};

		args = args.trimmedPrefix();
		if (args.hasPrefix('#')) {
			auto parts = args.exceptPrefix(1).partition(' ');
			std::uint32_t index = nCine::stou32(parts[0].data(), parts[0].size());
			for (auto& [peer, peerDesc] : peers) {
				if (!parts[0].empty() && peerDesc->RemotePeer && peerDesc->Player != nullptr && peerDesc->Player->GetPlayerIndex() == index) {
					target = fromPeer(*peerDesc);
					args = parts[2].trimmed();
					return true;
				}
			}
			Reply(UI::MessageLevel::Error, "No player with this number is connected"_s);
			return false;
		}

		String uniquePlayerId;
		auto words = args.partition(' ');
		if (ServerAdministration::TryParsePlayerId(words[0], uniquePlayerId)) {
			target = Target{ {}, uniquePlayerId, {}, {}, false };
			for (auto& recent : _networkManager.GetAdministration()->GetRecentPlayers()) {
				if (recent.UniquePlayerId == uniquePlayerId) {
					target.Name = recent.Name;
					target.Address = recent.Address;
				}
			}
			for (auto& [peer, peerDesc] : peers) {
				if (peerDesc->RemotePeer && peerDesc->IsAuthenticated && ServerAdministration::GetPlayerId(*peerDesc) == uniquePlayerId) {
					target = fromPeer(*peerDesc);
				}
			}
			args = words[2].trimmed();
			return true;
		}

		// Names can contain spaces, so the longest one the arguments start with is it, in quotes it's exactly that one
		String typed = StringUtils::lowercase(args);
		bool isQuoted = typed.hasPrefix('"');
		std::size_t length = 0;
		std::int32_t count = 0;
		auto consider = [&](StringView name, Target&& candidate) {
			String lowercaseName = StringUtils::lowercase(name);
			if (isQuoted) {
				lowercaseName = String("\""_s + lowercaseName + "\""_s);
			}
			if (name.empty() || !typed.hasPrefix(lowercaseName) || (typed.size() > lowercaseName.size() && typed[lowercaseName.size()] != ' ') ||
				lowercaseName.size() < length || (lowercaseName.size() == length && candidate.UniquePlayerId == target.UniquePlayerId)) {
				return;
			}
			count = (lowercaseName.size() > length ? 1 : count + 1);
			length = lowercaseName.size();
			target = Death::move(candidate);
		};
		for (auto& [peer, peerDesc] : peers) {
			if (peerDesc->RemotePeer && peerDesc->IsAuthenticated) {
				consider(peerDesc->PlayerName, fromPeer(*peerDesc));
			}
		}
		if (count == 0) {
			for (auto& recent : _networkManager.GetAdministration()->GetRecentPlayers()) {
				consider(recent.Name, Target{ recent.Name, recent.UniquePlayerId, recent.Address, {}, false });
			}
		}

		if (count != 1) {
			Reply(UI::MessageLevel::Error, count == 0 ? "No player with this name is or was connected"_s
				: "There are more players with this name, use # and the number from /players, or the ID"_s);
			return false;
		}
		args = args.exceptPrefix(length).trimmed();
		return true;
	}

	AccessEntry AdminCommands::TakeEntry(StringView args, StringView playerName)
	{
		AccessEntry entry;
		entry.Name = playerName;
		entry.By = _actor.Name;

		auto words = args.partition(' ');
		TimeSpan duration;
		if (TryParseDuration(words[0], duration)) {
			entry.Until = GetEndTime(DateTime::UtcNow(), duration);
			args = words[2].trimmed();
		}
		entry.Reason = args;
		return entry;
	}

	void AdminCommands::ProcessBan(StringView args)
	{
		if (args.empty()) {
			Reply(UI::MessageLevel::Error, "Usage: /ban <player> [<time>] [<reason>], /ban ip <address or range> [<time>] [<reason>]"_s);
			return;
		}

		auto* administration = _networkManager.GetAdministration();
		if (args.hasPrefix("ip "_s)) {
			auto words = args.exceptPrefix(3).trimmedPrefix().partition(' ');
			AccessEntry entry = TakeEntry(words[2].trimmed(), {});
			ReplyResult(administration->BanAddress(_actor, words[0], entry), format("Address {} was banned {}", words[0], DescribeTime(entry)));
			return;
		}

		Target target;
		if (TryTakeTarget(args, target)) {
			AccessEntry entry = TakeEntry(args, target.Name);
			ReplyResult(administration->BanPlayer(_actor, target.UniquePlayerId, entry), format("Player \"{}\" ({}) was banned {}{}",
				target.Name, target.UniquePlayerId, DescribeTime(entry), target.Address.empty() ? String() : String(", the address is "_s + target.Address)));
		}
	}

	void AdminCommands::ProcessUnban(StringView args)
	{
		if (args.empty()) {
			Reply(UI::MessageLevel::Error, "Usage: /unban <player, ID, address or range>"_s);
			return;
		}

		if (args.size() > 2 && args.hasPrefix('"') && args.hasSuffix('"')) {
			args = args.exceptPrefix(1).exceptSuffix(1);
		}

		auto* administration = _networkManager.GetAdministration();
		String removed;
		AccessResult result = administration->Unban(_actor, args, removed);
		if (result == AccessResult::NotFound && !removed.empty()) {
			Reply(UI::MessageLevel::Error, format("This address is banned by {}, use /unban {} to allow all of them", removed, removed));
			return;
		}
		ReplyResult(result, format("{} isn't banned anymore", removed));
	}

	void AdminCommands::ProcessBanList()
	{
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		DateTime now = DateTime::UtcNow();
		std::uint32_t count = 0;
		for (const auto& [uniquePlayerId, entry] : serverConfig.BannedUniquePlayerIDs) {
			if (!entry.IsExpired(now)) {
				Reply(UI::MessageLevel::Confirm, String(uniquePlayerId + DescribeEntry(entry)));
				count++;
			}
		}
		for (const auto& address : serverConfig.BannedIPAddresses) {
			if (!address.Entry.IsExpired(now)) {
				Reply(UI::MessageLevel::Confirm, String(address.Key + (address.IsValid ? ""_s : " - not a valid address, nobody is banned by it"_s) + DescribeEntry(address.Entry)));
				count++;
			}
		}
		Reply(UI::MessageLevel::Confirm, format("{} bans", count));
	}

	void AdminCommands::ProcessMute(StringView args)
	{
		if (args.empty()) {
			Reply(UI::MessageLevel::Error, "Usage: /mute <player> [<time>] [<reason>]"_s);
			return;
		}

		Target target;
		if (TryTakeTarget(args, target)) {
			AccessEntry entry = TakeEntry(args, target.Name);
			ReplyResult(_networkManager.GetAdministration()->MutePlayer(_actor, target.UniquePlayerId, entry), format("Player \"{}\" was muted {}",
				target.Name, entry.Until.IsValid() ? DescribeTime(entry) : String("until the server is restarted"_s)));
		}
	}

	void AdminCommands::ProcessUnmute(StringView args)
	{
		if (args.empty()) {
			Reply(UI::MessageLevel::Error, "Usage: /unmute <player>"_s);
			return;
		}

		Target target;
		if (TryTakeTarget(args, target)) {
			ReplyResult(_networkManager.GetAdministration()->UnmutePlayer(_actor, target.UniquePlayerId), format("Player \"{}\" isn't muted anymore", target.Name));
		}
	}

	void AdminCommands::ProcessMessage(StringView args)
	{
		Target target;
		if (args.empty()) {
			Reply(UI::MessageLevel::Error, "Usage: /msg <player> <message>"_s);
		} else if (TryTakeTarget(args, target)) {
			if (!target.IsConnected) {
				Reply(UI::MessageLevel::Error, "The player isn't connected anymore"_s);
			} else if (args.empty()) {
				Reply(UI::MessageLevel::Error, "The message is empty"_s);
			} else {
				_levelHandler.SendMessage(target.RemotePeer, UI::MessageLevel::Chat, ServerMessage(ServerMessageType::PrivateMessage, _actor.Name, args));
				Reply(UI::MessageLevel::Confirm, format("The message was sent to \"{}\"", target.Name));
			}
		}
	}

	void AdminCommands::ProcessAnnounce(StringView args)
	{
		auto& scheduler = _networkManager.GetAdministration()->GetAnnouncements();
		DateTime now = DateTime::UtcNow();

		if (args == "list"_s) {
			for (const auto& item : scheduler.GetItems()) {
				String when = (item.NextTime.IsValid() ? String("in "_s + DurationToString(item.NextTime - now)) : String("never"_s));
				Reply(UI::MessageLevel::Confirm, item.Number != 0 ? format("#{} - {} - {}", item.Number, when, item.Content.Message)
					: format("{} - {}", when, item.Content.Message));
			}
			Reply(UI::MessageLevel::Confirm, format("{} announcements", std::uint32_t(scheduler.GetItems().size())));
			return;
		}
		if (args.hasPrefix("cancel "_s)) {
			StringView number = args.exceptPrefix(7).trimmed();
			if (number.hasPrefix('#')) {
				number = number.exceptPrefix(1);
			}
			if (scheduler.Cancel(nCine::stou32(number.data(), number.size()))) {
				_networkManager.GetAdministration()->LogAction(_actor, format("cancelled announcement #{}", number));
				Reply(UI::MessageLevel::Confirm, "The announcement was cancelled"_s);
			} else {
				Reply(UI::MessageLevel::Error, "Only announcements with a number from /announce list can be cancelled"_s);
			}
			return;
		}

		bool isAlert = args.hasPrefix("alert "_s);
		auto words = (isAlert ? args.exceptPrefix(6).trimmedPrefix() : args).partition(' ');
		StringView message = words[2].trimmed();
		TimeSpan delay;
		if (!TryParseDuration(words[0], delay) || message.empty()) {
			Reply(UI::MessageLevel::Error, "Usage: /announce [alert] <time> <message>, /announce list, /announce cancel <number>, time is e.g. 10m"_s);
			return;
		}
		if (message.size() > Announcement::MaxMessageLength) {
			Reply(UI::MessageLevel::Error, "The message is too long"_s);
			return;
		}
		std::uint32_t number = scheduler.AddOnce(message, isAlert, now + delay);
		if (number == 0) {
			Reply(UI::MessageLevel::Error, "Too many announcements are waiting already"_s);
			return;
		}
		_networkManager.GetAdministration()->LogAction(_actor, format("planned announcement #{} in {}: {}", number, DurationToString(delay), message));
		Reply(UI::MessageLevel::Confirm, format("Announcement #{} will be shown in {}", number, DurationToString(delay)));
	}

#if defined(WITH_LEVEL_PACKS)
	void AdminCommands::ProcessPacks(StringView args)
	{
		ServerAdministration* administration = _networkManager.GetAdministration();
		LevelPackTasks& tasks = administration->GetLevelPackTasks();
		auto parts = args.trimmed().partition(' ');
		StringView command = parts[0];
		StringView value = parts[2].trimmed();
		AdminActionResult result;
		String successMessage;

		if (command.empty() || command == "list"_s) {
			auto packs = LevelPacks::LevelPackLibrary::Get().GetPacks();
			Reply(UI::MessageLevel::Confirm, format("Installed level packs: {}", std::uint32_t(packs.size())));
			for (const auto& pack : packs) {
				Reply(UI::MessageLevel::Confirm, format("{} - {} ({} levels)", pack->GetEpisodePrefix(), pack->Title, std::uint32_t(pack->Levels.size())));
			}
			AdminPackState state;
			tasks.FillTask(state);
			if (state.Task != AdminPackTask::None) {
				Reply(UI::MessageLevel::Confirm, format("{} \"{}\" - {}%", state.Task == AdminPackTask::Upload ? "Uploading"_s : "Installing"_s, state.TaskName, state.TaskPercent));
			}
			return;
		} else if (command == "install"_s && !value.empty()) {
			// An admin could read or reach anything from the server by a path, so it's only for whoever runs it
			result = (_actor.UniquePlayerId.empty() ? tasks.InstallFile(_actor, value) : tasks.InstallArchive(_actor, value));
			// Converting takes a while, the game goes on meanwhile
			successMessage = format("Installing level pack \"{}\", /packs tells how far it is and the result is in the log", value);
		} else if (command == "remove"_s && !value.empty()) {
			result = administration->RemoveLevelPack(_actor, value.hasPrefix('+') ? LevelPacks::LevelPackLibrary::GetPackId(value) : value);
			successMessage = format("Level pack \"{}\" was removed", value);
		} else if (command == "cancel"_s) {
			result = tasks.Cancel(_actor);
			successMessage = "The level pack won't be installed"_s;
		} else {
			Reply(UI::MessageLevel::Confirm, "Usage: /packs [list | install <file> | remove <id> | cancel]"_s);
			return;
		}

		switch (result) {
			case AdminActionResult::Success: Reply(UI::MessageLevel::Confirm, successMessage); break;
			case AdminActionResult::NotFound: {
				Reply(UI::MessageLevel::Error, command == "install"_s && !_actor.UniquePlayerId.empty()
					? "There's no such archive in LevelPacks/Archives on the server"_s : "Nothing like that was found"_s);
				break;
			}
			case AdminActionResult::InUse: Reply(UI::MessageLevel::Error, "One of its levels is being played right now"_s); break;
			case AdminActionResult::Busy: Reply(UI::MessageLevel::Error, "Another level pack is being uploaded, installed or removed"_s); break;
			case AdminActionResult::NotSaved: Reply(UI::MessageLevel::Error, "Files can't be changed, the reason is in the log"_s); break;
			default: Reply(UI::MessageLevel::Error, "This isn't possible right now"_s); break;
		}
	}
#endif
}

#endif
