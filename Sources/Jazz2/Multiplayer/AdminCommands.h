#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "ServerAdministration.h"
#include "../UI/InGameConsole.h"

namespace Jazz2::Multiplayer
{
	class MpLevelHandler;

	/**
		@brief Console commands about players and the server that don't depend on the running round

		Bans, mutes, private messages, planned announcements and level packs. What they do is in @ref ServerAdministration, this class only
		understands what was typed and answers in words.
	*/
	class AdminCommands
	{
	public:
		/** @brief Creates a new instance that answers to the peer, or to the console of the server if it isn't valid */
		AdminCommands(MpLevelHandler& levelHandler, NetworkManager& networkManager, const Peer& peer, const AdminActor& actor);

		/** @brief Processes a line, returns `false` if it isn't one of the commands */
		bool Process(StringView line);

	private:
#ifndef DOXYGEN_GENERATING_OUTPUT
		// Player a command is about, it doesn't have to be connected anymore
		struct Target {
			String Name;
			String UniquePlayerId;
			String Address;
			Peer RemotePeer;
			bool IsConnected;
		};
#endif

		MpLevelHandler& _levelHandler;
		NetworkManager& _networkManager;
		Peer _peer;
		const AdminActor& _actor;

		bool IsAllowed(AdminRights required);
		void Reply(UI::MessageLevel level, StringView message);
		void ReplyResult(AccessResult result, StringView successMessage);
		// Takes the player from the beginning of the arguments, answers and returns `false` if there's none or more of them
		bool TryTakeTarget(StringView& args, Target& target);
		// Takes the time and the reason
		AccessEntry TakeEntry(StringView args, StringView playerName);

		void ProcessBan(StringView args);
		void ProcessUnban(StringView args);
		void ProcessBanList();
		void ProcessMute(StringView args);
		void ProcessUnmute(StringView args);
		void ProcessMessage(StringView args);
		void ProcessAnnounce(StringView args);
#if defined(WITH_LEVEL_PACKS)
		void ProcessPacks(StringView args);
#endif
	};
}

#endif
