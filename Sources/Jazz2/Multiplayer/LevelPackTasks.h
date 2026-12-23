#pragma once

#if (defined(WITH_MULTIPLAYER) && defined(WITH_LEVEL_PACKS)) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "AdminProtocol.h"
#include "Peer.h"

#include <atomic>
#include <memory>

#include <Containers/Function.h>
#include <Cryptography/Sha256.h>
#include <IO/Stream.h>

#if defined(WITH_THREADS)
#	include <Threading/Thread.h>
#endif

namespace Jazz2::Multiplayer
{
	class NetworkManager;
	class ServerAdministration;
	struct AdminActor;
	struct PeerDescriptor;

	/**
		@brief Installing, uploading and removing of level packs on a running server

		Belongs to @ref ServerAdministration, which decides who is allowed to do it. Only one level pack is uploaded or
		installed at a time. It's installed by a thread of its own where there are any, everything else here is used only by
		the main thread.
	*/
	class LevelPackTasks
	{
	public:
		/** @brief Creates a new instance */
		LevelPackTasks(NetworkManager& networkManager, ServerAdministration& administration);
		/** @brief Cancels what is running and waits until it ends */
		~LevelPackTasks();

		LevelPackTasks(const LevelPackTasks&) = delete;
		LevelPackTasks& operator=(const LevelPackTasks&) = delete;

		/** @brief Returns the directory with archives that can be installed by their name, or an empty string if there can't be any */
		static String GetArchivesPath();

		/** @brief Installs a level pack from an archive in the directory of archives, returns right after it starts */
		AdminActionResult InstallArchive(const AdminActor& actor, StringView name);
		/** @brief Installs a level pack from any file, only for whoever runs the server, returns right after it starts */
		AdminActionResult InstallFile(const AdminActor& actor, StringView path);
		/** @brief Removes a level pack, but not the one that @p currentLevelName belongs to */
		AdminActionResult Remove(const AdminActor& actor, StringView id, StringView currentLevelName);
		/** @brief Cancels the upload or the installation that is running */
		AdminActionResult Cancel(const AdminActor& actor);

		/** @brief Handles @ref AdminRequestType::Upload */
		void HandleUpload(const Peer& peer, const std::shared_ptr<PeerDescriptor>& peerDesc, ArrayView<const std::uint8_t> data);


		/** @brief Called in every frame, returns `true` if an installation has just ended */
		bool Update();
		/** @brief Fills in what admins see */
		void FillState(StringView currentLevelName, AdminPackState& state);
		/** @brief Fills in only what is being done right now */
		void FillTask(AdminPackState& state) const;

	private:
#ifndef DOXYGEN_GENERATING_OUTPUT
		struct Upload {
			Peer Sender;
			std::shared_ptr<PeerDescriptor> SenderDesc;	// Another player can get the same peer later
			std::uint32_t Number;
			std::uint64_t Size;
			std::uint64_t ReceivedBytes;
			std::uint64_t ConfirmedBytes;				// What the sender knows about, it sends only a bit more than that
			std::uint64_t LastConfirmedMs;
			float AllowedBytes;							// How much can be confirmed now, it can be a debt too
			std::unique_ptr<Death::IO::Stream> File;
			Death::Cryptography::Sha256 Hash;
		};
#endif

		NetworkManager& _networkManager;
		ServerAdministration& _administration;
		AdminPackTask _task;
		String _taskName;						// Name of the archive
		String _taskActorName;					// Who began it, for the log
		String _taskActorId;
		std::unique_ptr<Upload> _upload;
		SmallVector<AdminPackArchive, 0> _archives;	// See UpdateArchives()
		std::uint64_t _archivesMs;
		std::uint32_t _lastNumber;
		AdminPackResult _lastResult;
		String _lastName;
#if defined(WITH_THREADS)
		Death::Threading::Thread _thread;
#endif
		// These belong to the thread until it's done
		String _archivePath;
		bool _isTemporary;						// The archive was uploaded and is deleted at the end
		String _installedId;
		AdminPackResult _installResult;
		Function<void(float)> _onProgress;
		std::atomic<std::uint32_t> _percent;
		std::atomic<bool> _isDone;
		std::atomic<bool> _isCancelled;

		static String GetUploadPath(bool create);
		void UpdateArchives();
		void Begin(const AdminActor& actor, AdminPackTask task, StringView name);
		void StartInstalling(StringView path, bool isTemporary);
		void Install();
		void FinishInstalling();
		// Confirms received data, and drops an upload that has stopped
		void UpdateUpload();
		// Ends the upload and tells its sender why
		void AbortUpload(AdminActionResult result);
		void SendStatus(const Peer& peer, std::uint32_t number, AdminActionResult result, bool isDone, std::uint64_t receivedBytes);
	};
}

#endif
