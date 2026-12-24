#include "AdminClient.h"

#if defined(WITH_MULTIPLAYER)

#include "NetworkManager.h"
#include "ServerAdministration.h"
#include "../PreferencesCache.h"
#include "../../nCine/Base/Clock.h"
#include "../../nCine/Base/TimeStamp.h"

#if defined(WITH_ADMIN_PANEL)
#	include <Cryptography/Sha256.h>
#	include <IO/FileSystem.h>
#	if defined(WITH_LEVEL_PACKS)
#		include "LevelPackTasks.h"
#	endif
#endif

namespace Jazz2::Multiplayer
{
	namespace
	{
		std::uint64_t GetNowMs()
		{
			return TimeStamp::Now().GetTicks() * 1000 / nCine::clock().GetFrequency();
		}
	}

#if defined(WITH_ADMIN_PANEL)
	struct AdminClient::Upload
	{
		// Parts of the file on the way at once, a few are enough because the server answers each of them in a frame
		static constexpr std::uint32_t MaxPartsOnWay = 8;

		std::uint32_t Number;
		std::unique_ptr<Death::IO::Stream> File;
		Death::Cryptography::Sha256 Hash;
		std::uint64_t Size;
		std::uint64_t SentBytes;
		std::uint64_t ReceivedBytes;
		bool IsEndSent;
		std::uint32_t PartsAllowed;
		std::uint32_t PartsSinceChange;
		std::uint64_t ShortestDelayMs;
		std::uint64_t SentMs[MaxPartsOnWay];
		ResultCallback Callback;
	};
#endif

	AdminClient::AdminClient(NetworkManager& networkManager)
		: _networkManager(&networkManager), _page(AdminPage::None), _arePlayersNeeded(false), _teamCount(0), _snapshotVersion(0), _configRevision(0), _snapshotMs(0), _activeMs(0), _lastNumber(0)
#if defined(WITH_ADMIN_PANEL)
			, _lastUploadNumber(0)
#endif
	{
	}

	AdminClient::~AdminClient()
	{
		// Upload is complete only here
	}

	bool AdminClient::IsLocal() const
	{
		return (_networkManager != nullptr && _networkManager->GetAdministration() != nullptr);
	}

	AdminRights AdminClient::GetRights() const
	{
		if (_networkManager == nullptr) {
			return AdminRights::None;
		}
		if (IsLocal()) {
			return AdminRights::All;
		}
		auto peerDesc = _networkManager->GetPeerDescriptor(LocalPeer);
		return (peerDesc != nullptr ? peerDesc->Rights : AdminRights::None);
	}

	bool AdminClient::CanOpenPage(AdminPage page) const
	{
#if !defined(WITH_LEVEL_PACKS)
		if (page == AdminPage::Packs && IsLocal()) {
			return false;
		}
#endif
		AdminRights rights = GetRights();
		return (rights != AdminRights::None && HasAdminRights(rights, GetRequiredRights(page)));
	}

	void AdminClient::OpenPage(AdminPage page)
	{
		if (page != AdminPage::None && !CanOpenPage(page)) {
			page = AdminPage::None;
		}
		_page = page;
		_snapshotMs = 0;
		if (_snapshot.Page != page) {
			_snapshot = AdminSnapshot();
			_snapshotVersion++;
		}

		SendPage();
	}

	void AdminClient::SetPlayersNeeded(bool areNeeded)
	{
		if (_arePlayersNeeded != areNeeded) {
			_arePlayersNeeded = areNeeded;
			_snapshotMs = 0;
			SendPage();
		}
	}

	void AdminClient::SendPage()
	{
		if (_networkManager == nullptr) {
			return;
		}
		if (ServerAdministration* administration = _networkManager->GetAdministration()) {
			administration->OnPageOpened(_page);
		} else {
			MemoryStream packet(13);
			packet.WriteValue<std::uint8_t>((std::uint8_t)AdminRequestType::OpenPage);
			packet.WriteValue<std::uint8_t>((std::uint8_t)_page);
			packet.WriteVariableUint64(_configRevision);
			packet.WriteValue<std::uint8_t>(_arePlayersNeeded ? 1 : 0);
			_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::AdminRequest, packet);
		}
	}

	void AdminClient::KeepActive()
	{
		constexpr std::uint64_t KeepActiveIntervalMs = 20 * 1000;

		if (_networkManager == nullptr) {
			return;
		}
		if (IsLocal()) {
			for (auto& [peer, peerDesc] : _networkManager->GetPeers()) {
				if (!peerDesc->RemotePeer) {
					peerDesc->IdleElapsedFrames = 0.0f;
				}
			}
			return;
		}
		std::uint64_t nowMs = GetNowMs();
		if (nowMs - _activeMs >= KeepActiveIntervalMs) {
			// Any request counts, this one changes nothing
			_activeMs = nowMs;
			OpenPage(_page);
		}
	}

	void AdminClient::LogOut()
	{
		if (_networkManager != nullptr && !IsLocal()) {
			_networkManager->LogoutAsAdmin();
		}
	}

	void AdminClient::Detach()
	{
		_networkManager = nullptr;
		_pendingActions.clear();
		_players.clear();
#if defined(WITH_ADMIN_PANEL)
		_upload = nullptr;
#endif
	}

	void AdminClient::Execute(const AdminAction& action, ResultCallback&& callback)
	{
		if (_networkManager == nullptr) {
			return;
		}
		if (ServerAdministration* administration = _networkManager->GetAdministration()) {
			String output;
			AdminActor actor{ PreferencesCache::GetEffectivePlayerName(), AdminRights::All, {} };
			AdminActionResult result = administration->Execute(actor, action, output);
			_snapshotMs = 0;
			if (callback) {
				callback(result, output);
			}
			return;
		}

		std::uint32_t number = ++_lastNumber;
		MemoryStream packet(64);
		packet.WriteValue<std::uint8_t>((std::uint8_t)AdminRequestType::Execute);
		packet.WriteVariableUint32(number);
		action.Write(packet);
		_pendingActions.push_back(PendingAction{ number, Death::move(callback) });
		_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::AdminRequest, packet);
	}

	void AdminClient::Update()
	{
		constexpr std::uint64_t SnapshotIntervalMs = 1000;

		ServerAdministration* administration = (_networkManager != nullptr ? _networkManager->GetAdministration() : nullptr);
		if (administration == nullptr || (_page == AdminPage::None && !_arePlayersNeeded)) {
			return;
		}
		std::uint64_t nowMs = GetNowMs();
		if (_snapshotMs == 0 || nowMs - _snapshotMs >= SnapshotIntervalMs) {
			_snapshotMs = nowMs;
			if (_page != AdminPage::None) {
				AdminSnapshot snapshot;
				administration->FillSnapshot(_page, AdminRights::All, _configRevision, snapshot);
				UseSnapshot(Death::move(snapshot));
			}
			if (_arePlayersNeeded && _page != AdminPage::Players) {
				AdminSnapshot snapshot;
				administration->FillSnapshot(AdminPage::Players, AdminRights::All, 0, snapshot);
				UseSnapshot(Death::move(snapshot));
			}
		}
	}

	void AdminClient::UseSnapshot(AdminSnapshot&& snapshot)
	{
		if (snapshot.Page == AdminPage::Players) {
			_players = snapshot.Players;
			_teamCount = snapshot.TeamCount;
		}
		// Data of the previous page can still be on the way
		if (snapshot.Page != _page) {
			return;
		}
		_snapshot = Death::move(snapshot);
		if (!_snapshot.Config.empty()) {
			_config = Death::move(_snapshot.Config);
			_configRevision = _snapshot.ConfigRevision;
			_snapshot.Config = {};
		}
		_snapshotVersion++;
	}

	bool AdminClient::OnResponse(AdminResponseType type, ArrayView<const std::uint8_t> data)
	{
		MemoryStream packet(data);
		switch (type) {
			case AdminResponseType::Snapshot: {
				AdminSnapshot snapshot;
				if (!AdminSnapshot::TryRead(packet, snapshot)) {
					return false;
				}
				UseSnapshot(Death::move(snapshot));
				return true;
			}
			case AdminResponseType::ActionResult: {
				std::uint32_t number = packet.ReadVariableUint32();
				std::uint8_t result = packet.ReadValue<std::uint8_t>();
				std::uint32_t length = packet.ReadVariableUint32();
				if (result >= std::uint8_t(AdminActionResult::Count) || std::int64_t(length) != packet.GetSize() - packet.GetPosition()) {
					return false;
				}
				String output{NoInit, length};
				packet.Read(output.data(), length);
				for (std::size_t i = 0; i < _pendingActions.size(); i++) {
					if (_pendingActions[i].Number == number) {
						// The callback can do something else right away
						ResultCallback callback = Death::move(_pendingActions[i].Callback);
						_pendingActions.erase(&_pendingActions[i]);
						if (callback) {
							callback(AdminActionResult(result), output);
						}
						break;
					}
				}
				return true;
			}
#if defined(WITH_ADMIN_PANEL)
			case AdminResponseType::UploadStatus: {
				AdminUploadStatus status;
				return (AdminUploadStatus::TryRead(packet, status) && OnUploadStatus(status));
			}
#endif
			default: return false;
		}
	}

#if defined(WITH_ADMIN_PANEL)
	void AdminClient::InstallPack(StringView path, ResultCallback&& callback)
	{
		if (_networkManager == nullptr) {
			return;
		}
		if (ServerAdministration* administration = _networkManager->GetAdministration()) {
#	if defined(WITH_LEVEL_PACKS)
			AdminActor actor{ PreferencesCache::GetEffectivePlayerName(), AdminRights::All, {} };
			AdminActionResult result = administration->GetLevelPackTasks().InstallFile(actor, path);
#	else
			AdminActionResult result = AdminActionResult::Unavailable;
#	endif
			_snapshotMs = 0;
			callback(result, {});
			return;
		}

		if (_upload != nullptr) {
			callback(AdminActionResult::Busy, {});
			return;
		}
		auto file = Death::IO::FileSystem::Open(path, Death::IO::FileAccess::Read);
		std::int64_t size = (file->IsValid() ? file->GetSize() : 0);
		if (size <= 0) {
			callback(AdminActionResult::Invalid, {});
			return;
		}
		_upload = std::make_unique<Upload>();
		_upload->Number = ++_lastUploadNumber;
		_upload->File = Death::move(file);
		_upload->Size = std::uint64_t(size);
		_upload->SentBytes = 0;
		_upload->ReceivedBytes = 0;
		_upload->IsEndSent = false;
		_upload->PartsAllowed = 2;
		_upload->PartsSinceChange = 0;
		_upload->ShortestDelayMs = UINT64_MAX;
		_upload->Callback = Death::move(callback);

		AdminUpload request;
		request.Number = _upload->Number;
		request.Step = AdminUploadStep::Begin;
		request.Name = Death::IO::FileSystem::GetFileName(path);
		request.Position = _upload->Size;
		SendUpload(request);
	}

	bool AdminClient::CancelUpload()
	{
		if (_upload == nullptr) {
			return false;
		}
		AdminUpload request;
		request.Number = _upload->Number;
		request.Step = AdminUploadStep::Cancel;
		SendUpload(request);
		_upload = nullptr;
		_snapshotMs = 0;
		return true;
	}

	std::int32_t AdminClient::GetUploadPercent() const
	{
		return (_upload != nullptr ? std::int32_t(_upload->ReceivedBytes * 100 / _upload->Size) : -1);
	}

	bool AdminClient::OnUploadStatus(const AdminUploadStatus& status)
	{
		if (_upload == nullptr || status.Number != _upload->Number) {
			// Of an upload that was cancelled here meanwhile
			return true;
		}
		if (status.Result != AdminActionResult::Success || status.IsDone) {
			FinishUpload(status.Result);
			return true;
		}
		if (status.ReceivedBytes > _upload->SentBytes || status.ReceivedBytes < _upload->ReceivedBytes) {
			return false;
		}

		if (status.ReceivedBytes > _upload->ReceivedBytes) {
			// A connection that is full delays also the game, it's known by answers that take longer than they could
			constexpr std::uint64_t AllowedDelayMs = 100;

			std::uint64_t part = (status.ReceivedBytes - 1) / AdminUpload::MaxDataSize;
			std::uint64_t delayMs = GetNowMs() - _upload->SentMs[part % Upload::MaxPartsOnWay];
			_upload->ShortestDelayMs = std::min(_upload->ShortestDelayMs, delayMs);
			// More of them can be confirmed at once
			_upload->PartsSinceChange += std::uint32_t(part + 1 - _upload->ReceivedBytes / AdminUpload::MaxDataSize);
			if (_upload->PartsSinceChange >= _upload->PartsAllowed) {
				_upload->PartsSinceChange = 0;
				if (delayMs > _upload->ShortestDelayMs * 2 + AllowedDelayMs) {
					_upload->PartsAllowed = std::max<std::uint32_t>(_upload->PartsAllowed / 2, 1);
				} else if (_upload->PartsAllowed < Upload::MaxPartsOnWay) {
					_upload->PartsAllowed++;
				}
			}
			_upload->ReceivedBytes = status.ReceivedBytes;
		}
		SendUploadData();
		return true;
	}

	void AdminClient::SendUploadData()
	{
		AdminUpload request;
		request.Number = _upload->Number;
		request.Step = AdminUploadStep::Data;
		std::uint8_t buffer[AdminUpload::MaxDataSize];
		while (_upload->SentBytes < _upload->Size && _upload->SentBytes - _upload->ReceivedBytes < std::uint64_t(_upload->PartsAllowed) * AdminUpload::MaxDataSize) {
			std::int64_t size = std::int64_t(std::min<std::uint64_t>(_upload->Size - _upload->SentBytes, AdminUpload::MaxDataSize));
			if (_upload->File->Read(buffer, size) != size) {
				LOGE("Archive with the level pack cannot be read");
				request.Step = AdminUploadStep::Cancel;
				SendUpload(request);
				FinishUpload(AdminActionResult::Invalid);
				return;
			}
			_upload->Hash.Update(buffer, std::size_t(size));
			_upload->SentMs[(_upload->SentBytes / AdminUpload::MaxDataSize) % Upload::MaxPartsOnWay] = GetNowMs();
			request.Position = _upload->SentBytes;
			request.Data = arrayView(buffer, std::size_t(size));
			SendUpload(request);
			_upload->SentBytes += std::uint64_t(size);
		}

		if (_upload->SentBytes == _upload->Size && !_upload->IsEndSent) {
			_upload->IsEndSent = true;
			std::uint8_t hash[Death::Cryptography::Sha256::DigestLength];
			_upload->Hash.Finish(hash);
			request.Step = AdminUploadStep::End;
			request.Position = _upload->Size;
			request.Data = arrayView(hash);
			SendUpload(request);
		}
	}

	void AdminClient::SendUpload(const AdminUpload& request)
	{
		MemoryStream packet(32 + request.Name.size() + request.Data.size());
		packet.WriteValue<std::uint8_t>((std::uint8_t)AdminRequestType::Upload);
		request.Write(packet);
		_networkManager->SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::AdminRequest, packet);
	}

	void AdminClient::FinishUpload(AdminActionResult result)
	{
		// The callback can begin another one right away
		ResultCallback callback = Death::move(_upload->Callback);
		_upload = nullptr;
		callback(result, {});
	}
#endif
}

#endif
