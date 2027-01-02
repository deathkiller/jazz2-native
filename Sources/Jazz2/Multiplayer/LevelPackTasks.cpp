#include "LevelPackTasks.h"

#if defined(WITH_MULTIPLAYER) && defined(WITH_LEVEL_PACKS)

#include "MutatorCatalog.h"
#include "NetworkManager.h"
#include "PacketTypes.h"
#include "ServerAdministration.h"
#include "../ContentResolver.h"
#include "../LevelPacks/LevelPackLibrary.h"
#include "../../nCine/Base/Algorithms.h"
#include "../../nCine/Base/Clock.h"
#include "../../nCine/Base/TimeStamp.h"

#include <algorithm>
#include <cstring>

#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <IO/FileSystem.h>

using namespace Death::Containers::Literals;
using namespace Death::IO;
using namespace Jazz2::LevelPacks;

namespace Jazz2::Multiplayer
{
	namespace
	{
		std::uint64_t GetNowMs()
		{
			return nCine::TimeStamp::Now().GetTicks() * 1000 / nCine::clock().GetFrequency();
		}

		AdminPackResult ToPackResult(LevelPackResult result)
		{
			switch (result) {
				case LevelPackResult::Success: return AdminPackResult::Success;
				case LevelPackResult::Cancelled: return AdminPackResult::Cancelled;
				case LevelPackResult::InvalidArchive: return AdminPackResult::InvalidArchive;
				case LevelPackResult::NoLevels: return AdminPackResult::NoLevels;
				case LevelPackResult::NameConflict: return AdminPackResult::NameConflict;
				case LevelPackResult::TooLarge: return AdminPackResult::TooLarge;
				case LevelPackResult::CannotWrite: return AdminPackResult::NotSaved;
				default: return AdminPackResult::Unavailable;
			}
		}
	}

	LevelPackTasks::LevelPackTasks(NetworkManager& networkManager, ServerAdministration& administration)
		: _networkManager(networkManager), _administration(administration), _task(AdminPackTask::None), _archivesMs(0), _lastNumber(0),
			_lastResult(AdminPackResult::Success), _isTemporary(false), _installResult(AdminPackResult::Success), _percent(0), _isDone(false), _isCancelled(false)
	{
		_onProgress = [this](float progress) {
			_percent.store(std::uint32_t(std::clamp(progress, 0.0f, 1.0f) * 100.0f), std::memory_order_relaxed);
		};
	}

	LevelPackTasks::~LevelPackTasks()
	{
		_isCancelled = true;
#if defined(WITH_THREADS)
		_thread.Join();
#endif
		if (_upload != nullptr) {
			_upload = nullptr;
			fs::RemoveFile(GetUploadPath(false));
		} else if (_task == AdminPackTask::Install && _isTemporary) {
			fs::RemoveFile(_archivePath);
		}
	}

	String LevelPackTasks::GetArchivesPath()
	{
		String storePath = ContentResolver::Get().GetLevelPacksPath(false);
		return (storePath.empty() ? String() : fs::CombinePath(storePath, "Archives"_s));
	}

	String LevelPackTasks::GetUploadPath(bool create)
	{
		String storePath = ContentResolver::Get().GetLevelPacksPath(create);
		if (storePath.empty()) {
			return {};
		}
		// Its content is deleted when the game starts, so nothing is left behind even if it's killed
		String path = fs::CombinePath(storePath, "Staging"_s);
		if (create) {
			fs::CreateDirectories(path);
		}
		return fs::CombinePath(path, "Upload.zip"_s);
	}

	AdminActionResult LevelPackTasks::InstallArchive(const AdminActor& actor, StringView name)
	{
		if (_task != AdminPackTask::None) {
			return AdminActionResult::Busy;
		}
		// Only one of the listed files, so the name can't lead anywhere else
		_archivesMs = 0;
		UpdateArchives();
		for (const AdminPackArchive& archive : _archives) {
			if (archive.Name == name) {
				Begin(actor, AdminPackTask::Install, archive.Name);
				StartInstalling(fs::CombinePath(GetArchivesPath(), archive.Name), false);
				return AdminActionResult::Success;
			}
		}
		return AdminActionResult::NotFound;
	}

	AdminActionResult LevelPackTasks::InstallFile(const AdminActor& actor, StringView path)
	{
		if (_task != AdminPackTask::None) {
			return AdminActionResult::Busy;
		}
		if (!fs::IsReadableFile(path)) {
			return AdminActionResult::NotFound;
		}
		Begin(actor, AdminPackTask::Install, fs::GetFileName(path));
		StartInstalling(path, false);
		return AdminActionResult::Success;
	}

	AdminActionResult LevelPackTasks::Remove(const AdminActor& actor, StringView id, StringView currentLevelName)
	{
		if (_task == AdminPackTask::Install) {
			return AdminActionResult::Busy;
		}
		auto& library = LevelPackLibrary::Get();
		auto pack = library.FindPack(id);
		if (pack == nullptr) {
			return AdminActionResult::NotFound;
		}
		if (LevelPackLibrary::GetPackId(currentLevelName) == pack->Id) {
			return AdminActionResult::InUse;
		}
		for (const String& mutator : _networkManager.GetServerConfiguration().Mutators) {
			// Players who join still download it
			String path, packPath;
			if (MutatorCatalog::TryFind(mutator, path, packPath) && LevelPackLibrary::GetPackId(packPath) == pack->Id) {
				return AdminActionResult::InUse;
			}
		}
		switch (library.Remove(pack->Id)) {
			case LevelPackResult::Success: break;
			case LevelPackResult::Busy: return AdminActionResult::Busy;
			case LevelPackResult::NotFound: return AdminActionResult::NotFound;
			default: return AdminActionResult::NotSaved;
		}
		_administration.LogAction(actor, format("removed level pack \"{}\" (+{})", pack->Title, pack->Id));
		return AdminActionResult::Success;
	}

	AdminActionResult LevelPackTasks::Cancel(const AdminActor& actor)
	{
		switch (_task) {
			case AdminPackTask::Upload: {
				_administration.LogAction(actor, format("cancelled the upload of level pack \"{}\"", _taskName));
				AbortUpload(AdminActionResult::Cancelled);
				return AdminActionResult::Success;
			}
			case AdminPackTask::Install: {
				// It ends in a moment, or not at all if it's almost done
				_isCancelled = true;
				return AdminActionResult::Success;
			}
			default: return AdminActionResult::NotFound;
		}
	}

	void LevelPackTasks::HandleUpload(const Peer& peer, const std::shared_ptr<PeerDescriptor>& peerDesc, ArrayView<const std::uint8_t> data)
	{
		AdminUpload request;
		if (!AdminUpload::TryRead(data, request)) {
			LOGD("[MP] ClientPacketType::AdminRequest [{}] - Invalid upload", peer);
			if (_upload != nullptr && _upload->SenderDesc == peerDesc) {
				AbortUpload(AdminActionResult::Invalid);
			}
			return;
		}
		bool isAllowed = HasAdminRights(peerDesc->Rights, AdminRights::Packs);

		if (request.Step == AdminUploadStep::Begin) {
			const std::uint64_t maxSize = std::uint64_t(_networkManager.GetServerConfiguration().MaxPackUploadSizeMB) * 1024 * 1024;
			// The name is only shown, never used as a path
			String name = NetworkManager::SanitizeText(fs::GetFileName(request.Name));
			AdminActionResult result = AdminActionResult::Success;
			if (isAllowed && _upload != nullptr && std::memcmp(_upload->SenderDesc->UniquePlayerID.data(), peerDesc->UniquePlayerID.data(), Uuid::Size) == 0) {
				// The admin came back from a lost connection, nobody will finish the previous one
				AbortUpload(AdminActionResult::Cancelled);
			}
			if (!isAllowed) {
				result = AdminActionResult::NotAllowed;
			} else if (_task != AdminPackTask::None) {
				result = AdminActionResult::Busy;
			} else if (maxSize == 0) {
				result = AdminActionResult::Unavailable;
			} else if (request.Position == 0 || request.Position > maxSize || name.empty()) {
				result = AdminActionResult::Invalid;
			} else {
				String path = GetUploadPath(true);
				std::unique_ptr<Stream> file = (!path.empty() ? fs::Open(path, FileAccess::Write) : nullptr);
				if (file == nullptr || !file->IsValid()) {
					result = AdminActionResult::NotSaved;
				} else {
					Begin(ServerAdministration::GetActor(*peerDesc), AdminPackTask::Upload, name);
					_upload = std::make_unique<Upload>();
					_upload->Sender = peer;
					_upload->SenderDesc = peerDesc;
					_upload->Number = request.Number;
					_upload->Size = request.Position;
					_upload->ReceivedBytes = 0;
					_upload->ConfirmedBytes = 0;
					_upload->LastConfirmedMs = GetNowMs();
					_upload->AllowedBytes = 0.0f;
					_upload->File = Death::move(file);
					peerDesc->IsUploading = true;
					LOGI("Admin \"{}\" [{}] uploads level pack \"{}\" ({} bytes)", peerDesc->PlayerName, peer, name, request.Position);
				}
			}
			SendStatus(peer, request.Number, result, false, 0);
			return;
		}

		// Data can still be on the way after the upload was cancelled
		if (_upload == nullptr || _upload->SenderDesc != peerDesc || _upload->Number != request.Number) {
			return;
		}
		if (!isAllowed) {
			AbortUpload(AdminActionResult::NotAllowed);
			return;
		}

		switch (request.Step) {
			case AdminUploadStep::Data: {
				if (request.Position != _upload->ReceivedBytes || request.Data.size() > _upload->Size - _upload->ReceivedBytes) {
					AbortUpload(AdminActionResult::Invalid);
					return;
				}
				std::int64_t size = std::int64_t(request.Data.size());
				if (_upload->File->Write(request.Data.data(), size) != size) {
					LOGE("Uploaded level pack \"{}\" cannot be written", _taskName);
					AbortUpload(AdminActionResult::NotSaved);
					return;
				}
				_upload->Hash.Update(request.Data.data(), request.Data.size());
				// Confirmed in Update(), so the sender doesn't send faster than it should
				_upload->ReceivedBytes += request.Data.size();
				break;
			}
			case AdminUploadStep::End: {
				std::uint8_t hash[Death::Cryptography::Sha256::DigestLength];
				static_assert(sizeof(hash) == AdminUpload::HashSize, "The hash is sent whole");
				_upload->Hash.Finish(hash);
				if (_upload->ReceivedBytes != _upload->Size || std::memcmp(hash, request.Data.data(), sizeof(hash)) != 0) {
					LOGW("Uploaded level pack \"{}\" isn't the file that was sent", _taskName);
					AbortUpload(AdminActionResult::Invalid);
					return;
				}
				// Closed, so everything is written before it's read
				std::uint32_t number = _upload->Number;
				std::uint64_t receivedBytes = _upload->ReceivedBytes;
				peerDesc->IsUploading = false;
				_upload = nullptr;
				_task = AdminPackTask::Install;
				_administration.RefreshPage(AdminPage::Packs);
				SendStatus(peer, number, AdminActionResult::Success, true, receivedBytes);
				StartInstalling(GetUploadPath(false), true);
				break;
			}
			default: {
				AbortUpload(AdminActionResult::Success);
				break;
			}
		}
	}


	bool LevelPackTasks::Update()
	{
		if (_upload != nullptr) {
			UpdateUpload();
		}
		if (_task != AdminPackTask::Install || !_isDone.load(std::memory_order_acquire)) {
			return false;
		}
		FinishInstalling();
		return true;
	}

	void LevelPackTasks::UpdateUpload()
	{
		// Data come every moment, so there's nobody to send them anymore
		constexpr std::uint64_t TimeoutMs = 30 * 1000;
		// Players share the connection of the server, less than NetworkManager::CheckPacketRate() lets through
		constexpr float MaxBytesPerMs = 2.0f * 1024.0f * 1024.0f / 1000.0f;
		constexpr float MaxAllowedBytes = 4.0f * AdminUpload::MaxDataSize;

		std::uint64_t nowMs = GetNowMs();
		std::uint64_t elapsedMs = nowMs - _upload->LastConfirmedMs;
		std::uint64_t waitingBytes = _upload->ReceivedBytes - _upload->ConfirmedBytes;
		if (_networkManager.GetPeerDescriptor(_upload->Sender) != _upload->SenderDesc || !_upload->SenderDesc->IsAuthenticated || (waitingBytes == 0 && elapsedMs > TimeoutMs)) {
			LOGW("Upload of level pack \"{}\" has stopped", _taskName);
			AbortUpload(AdminActionResult::Unavailable);
			return;
		}
		if (!HasAdminRights(_upload->SenderDesc->Rights, AdminRights::Packs)) {
			// The right can be taken away meanwhile, and with it the higher limit in NetworkManager::CheckPacketRate()
			AbortUpload(AdminActionResult::NotAllowed);
			return;
		}
		if (waitingBytes == 0 || _upload->AllowedBytes + elapsedMs * MaxBytesPerMs <= 0.0f) {
			return;
		}
		_upload->AllowedBytes = std::min(_upload->AllowedBytes + elapsedMs * MaxBytesPerMs, MaxAllowedBytes) - float(waitingBytes);
		_upload->ConfirmedBytes = _upload->ReceivedBytes;
		_upload->LastConfirmedMs = nowMs;
		SendStatus(_upload->Sender, _upload->Number, AdminActionResult::Success, false, _upload->ConfirmedBytes);
	}

	void LevelPackTasks::FillState(StringView currentLevelName, AdminPackState& state)
	{
		StringView currentId = LevelPackLibrary::GetPackId(currentLevelName);
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		for (const auto& manifest : LevelPackLibrary::Get().GetPacks()) {
			AdminPack& pack = state.Packs.emplace_back();
			pack.Id = manifest->Id;
			pack.Title = NetworkManager::SanitizeText(manifest->Title);
			pack.Authors = NetworkManager::SanitizeText(manifest->Authors);
			pack.Size = manifest->GetTotalSize();
			pack.LevelCount = std::uint32_t(manifest->Levels.size());
			pack.EpisodeCount = std::uint32_t(manifest->Episodes.size());
			pack.MissingCount = std::uint32_t(manifest->MissingAssets.size());
			for (const PlaylistEntry& entry : serverConfig.Playlist) {
				pack.PlaylistCount += (LevelPackLibrary::GetPackId(entry.LevelName) == manifest->Id ? 1 : 0);
			}
			for (const LevelPackFile& file : manifest->Files) {
				pack.HasScripts |= (file.Kind == LevelPackFileKind::Script);
			}
			pack.IsPlayed = (currentId == manifest->Id);
		}
		UpdateArchives();
		state.Archives.append(_archives.begin(), _archives.end());
		state.IsAvailable = !ContentResolver::Get().GetLevelPacksPath(false).empty();
		state.MaxUploadSize = std::uint64_t(serverConfig.MaxPackUploadSizeMB) * 1024 * 1024;
		FillTask(state);
	}

	void LevelPackTasks::FillTask(AdminPackState& state) const
	{
		state.Task = _task;
		state.TaskName = (_task != AdminPackTask::None ? _taskName : String());
		state.TaskPercent = std::uint8_t(_upload != nullptr ? _upload->ReceivedBytes * 100 / _upload->Size : _percent.load(std::memory_order_relaxed));
		state.LastNumber = _lastNumber;
		state.LastResult = _lastResult;
		state.LastName = _lastName;
	}

	void LevelPackTasks::UpdateArchives()
	{
		constexpr std::uint64_t IntervalMs = 5 * 1000;

		std::uint64_t nowMs = GetNowMs();
		if (_archivesMs != 0 && nowMs - _archivesMs < IntervalMs) {
			return;
		}
		_archivesMs = nowMs;
		_archives.clear();
		String path = GetArchivesPath();
		if (path.empty() || !fs::DirectoryExists(path)) {
			return;
		}
		for (auto item : fs::Directory(path, fs::EnumerationOptions::SkipDirectories)) {
			if (fs::GetExtension(item) == "zip"_s && _archives.size() < AdminSnapshot::MaxItems) {
				_archives.push_back(AdminPackArchive{ fs::GetFileName(item), std::uint64_t(std::max<std::int64_t>(fs::GetFileSize(item), 0)) });
			}
		}
		nCine::sort(_archives.begin(), _archives.end(), [](const AdminPackArchive& a, const AdminPackArchive& b) {
			return (StringUtils::lowercase(a.Name) < StringUtils::lowercase(b.Name));
		});
	}

	void LevelPackTasks::Begin(const AdminActor& actor, AdminPackTask task, StringView name)
	{
		_task = task;
		_taskName = name;
		_taskActorName = actor.Name;
		_taskActorId = actor.UniquePlayerId;
		_percent = 0;
		_administration.RefreshPage(AdminPage::Packs);
	}

	void LevelPackTasks::StartInstalling(StringView path, bool isTemporary)
	{
		_archivePath = path;
		_isTemporary = isTemporary;
		_installedId = {};
		_percent = 0;
		_isDone = false;
		_isCancelled = false;
#if defined(WITH_THREADS)
		_thread = Death::Threading::Thread([](void* arg) {
			static_cast<LevelPackTasks*>(arg)->Install();
		}, this);
#else
		Install();
#endif
	}

	void LevelPackTasks::Install()
	{
		LevelPackInfo info;
		info.ArchiveName = _taskName;
		_installResult = ToPackResult(LevelPackLibrary::Get().Install(_archivePath, info, Compatibility::ConversionProgress(&_onProgress), &_isCancelled, &_installedId));
		_isDone.store(true, std::memory_order_release);
	}

	void LevelPackTasks::FinishInstalling()
	{
#if defined(WITH_THREADS)
		_thread.Join();
#endif
		if (_isTemporary) {
			fs::RemoveFile(_archivePath);
		}
		_task = AdminPackTask::None;
		_lastNumber++;
		_lastResult = _installResult;
		_lastName = _taskName;
		if (_installResult == AdminPackResult::Success) {
			AdminActor actor{ _taskActorName, AdminRights::Packs, _taskActorId };
			_administration.LogAction(actor, format("installed level pack \"{}\" (+{})", _taskName, _installedId));
		} else {
			LOGW("Level pack \"{}\" wasn't installed ({})", _taskName, std::uint32_t(_installResult));
		}
	}

	void LevelPackTasks::AbortUpload(AdminActionResult result)
	{
		std::unique_ptr<Upload> upload = Death::move(_upload);
		upload->File = nullptr;
		upload->SenderDesc->IsUploading = false;
		fs::RemoveFile(GetUploadPath(false));
		_task = AdminPackTask::None;
		_administration.RefreshPage(AdminPage::Packs);
		// Nobody waits for it if it was the sender who ended it
		if (result != AdminActionResult::Success && _networkManager.GetPeerDescriptor(upload->Sender) == upload->SenderDesc) {
			SendStatus(upload->Sender, upload->Number, result, false, upload->ReceivedBytes);
		}
	}

	void LevelPackTasks::SendStatus(const Peer& peer, std::uint32_t number, AdminActionResult result, bool isDone, std::uint64_t receivedBytes)
	{
		MemoryStream packet(16);
		packet.WriteValue<std::uint8_t>((std::uint8_t)AdminResponseType::UploadStatus);
		AdminUploadStatus{ number, result, isDone, receivedBytes }.Write(packet);
		_networkManager.SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::AdminResponse, packet);
	}
}

#endif
