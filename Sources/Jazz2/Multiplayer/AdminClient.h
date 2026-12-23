#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "AdminProtocol.h"
#include "PacketTypes.h"

#include <Containers/Function.h>

#if defined(WITH_ADMIN_PANEL)
#	include <memory>
#endif

namespace Jazz2::Multiplayer
{
	class NetworkManager;

	/**
		@brief What the administration panel talks to

		On a server it asks @ref ServerAdministration directly, a client sends its requests to the server and waits for the
		answers. The panel doesn't know which of them it is. Used only by the main thread.
	*/
	class AdminClient
	{
	public:
		/** @brief Called with the result of an action, and with what only the admin should see, e.g., a new password */
		using ResultCallback = Function<void(AdminActionResult, StringView)>;

		/** @brief Creates a new instance */
		explicit AdminClient(NetworkManager& networkManager);
		~AdminClient();

		AdminClient(const AdminClient&) = delete;
		AdminClient& operator=(const AdminClient&) = delete;

		/** @brief Returns `true` if the server runs in this game */
		bool IsLocal() const;
		/** @brief Returns what the player is allowed to do */
		AdminRights GetRights() const;
		/** @brief Returns `true` if the player is allowed to open the page */
		bool CanOpenPage(AdminPage page) const;

		/** @brief Opens a page, its data comes in a moment and then once a second, @ref AdminPage::None stops it */
		void OpenPage(AdminPage page);
		/** @brief Returns the page that is open */
		AdminPage GetPage() const {
			return _page;
		}
		/** @brief Asks for data of players also while another page is open, or none, see @ref GetPlayers() */
		void SetPlayersNeeded(bool areNeeded);
		/** @brief Returns the last known data of players, the same as @ref AdminPage::Players has */
		const SmallVectorImpl<AdminPlayer>& GetPlayers() const {
			return _players;
		}
		/** @brief Returns the number of teams, zero if there are none, known together with @ref GetPlayers() */
		std::uint8_t GetTeamCount() const {
			return _teamCount;
		}
		/** @brief Returns the last data of the page that is open, or of no page if none came yet */
		const AdminSnapshot& GetSnapshot() const {
			return _snapshot;
		}
		/** @brief Returns what the configuration files say, see @ref AdminSnapshot::Config, empty if it isn't known yet */
		StringView GetConfig() const {
			return _config;
		}
		/** @brief Returns the version of @ref GetConfig(), zero if it isn't known yet */
		std::uint64_t GetConfigRevision() const {
			return _configRevision;
		}
		/** @brief Returns a number that changes with every new data */
		std::uint32_t GetSnapshotVersion() const {
			return _snapshotVersion;
		}

		/** @brief Does something, the callback is called later, or never if the connection is lost meanwhile */
		void Execute(const AdminAction& action, ResultCallback&& callback = {});

#if defined(WITH_ADMIN_PANEL) || defined(DOXYGEN_GENERATING_OUTPUT)
		/**
		 * @brief Installs a level pack from an archive on this device, it's sent to the server first
		 *
		 * The callback is called once the server begins to install it, or if it won't. The upload goes on also when the panel
		 * is closed or a level changes.
		 */
		void InstallPack(StringView path, ResultCallback&& callback);
		/** @brief Stops sending the archive, returns `false` if none is being sent */
		bool CancelUpload();
		/** @brief Returns how much of the archive the server has in percents, or -1 if none is being sent */
		std::int32_t GetUploadPercent() const;
#endif

		/** @brief Tells the server that the player isn't idle, called when the panel is used */
		void KeepActive();
		/** @brief Gives up the rights of an admin, not possible on a server */
		void LogOut();
		/** @brief Called when the connection ends, from then on the player has no rights */
		void Detach();

		/** @brief Called in every frame */
		void Update();
		/** @brief Called with an answer of the server without its type, returns `false` if it's not valid */
		bool OnResponse(AdminResponseType type, ArrayView<const std::uint8_t> data);

	private:
		void UseSnapshot(AdminSnapshot&& snapshot);
		// Tells the server what should be sent
		void SendPage();

		struct PendingAction {
			std::uint32_t Number;
			ResultCallback Callback;
		};

		NetworkManager* _networkManager;
		AdminPage _page;
		AdminSnapshot _snapshot;
		bool _arePlayersNeeded;
		SmallVector<AdminPlayer, 0> _players;
		std::uint8_t _teamCount;
		std::uint32_t _snapshotVersion;
		String _config;
		std::uint64_t _configRevision;
		std::uint64_t _snapshotMs;
		std::uint64_t _activeMs;
		std::uint32_t _lastNumber;
		SmallVector<PendingAction, 0> _pendingActions;

#if defined(WITH_ADMIN_PANEL)
		// Complete only in the source file
		struct Upload;
		std::unique_ptr<Upload> _upload;
		std::uint32_t _lastUploadNumber;

		bool OnUploadStatus(const AdminUploadStatus& status);
		void SendUploadData();
		void SendUpload(const AdminUpload& request);
		void FinishUpload(AdminActionResult result);
#endif
	};
}

#endif
