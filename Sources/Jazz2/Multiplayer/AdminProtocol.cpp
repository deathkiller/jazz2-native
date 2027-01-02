#include "AdminProtocol.h"

#if defined(WITH_MULTIPLAYER)

#include <cstring>

#include <Utf8.h>
#include <Core/Json/JsonValue.h>
#include <Core/Json/JsonWriter.h>

using namespace Death;
using namespace Death::Containers::Literals;
using namespace Death::Json;

namespace Jazz2::Multiplayer
{
	namespace
	{
		// A hundred years, more would only overflow somewhere
		constexpr std::uint64_t MaxDurationSecs = 100ull * 366 * 24 * 60 * 60;

		void WriteText(MemoryStream& packet, StringView text, std::uint32_t maxLength)
		{
			if (text.size() > maxLength) {
				// Not in the middle of a character
				text = text.prefix(Utf8::PrevChar(text, maxLength).second());
			}
			packet.WriteVariableUint32(std::uint32_t(text.size()));
			packet.Write(text.data(), std::int64_t(text.size()));
		}

		// Reading of data from the other side, the first thing that isn't valid makes everything after it fail too
		class Reader
		{
		public:
			explicit Reader(MemoryStream& packet)
				: _packet(packet), _isValid(true)
			{
			}

			bool IsValid() const {
				return _isValid;
			}

			std::int64_t GetRemaining() const {
				return _packet.GetSize() - _packet.GetPosition();
			}

			std::uint8_t ReadByte() {
				if (!_isValid || GetRemaining() < 1) {
					_isValid = false;
					return 0;
				}
				return _packet.ReadValue<std::uint8_t>();
			}

			template<class T>
			T ReadEnum() {
				std::uint8_t value = ReadByte();
				if (value >= std::uint8_t(T::Count)) {
					_isValid = false;
					return T(0);
				}
				return T(value);
			}

			std::uint64_t ReadNumber() {
				// Every number has at least one byte
				if (!_isValid || GetRemaining() < 1) {
					_isValid = false;
					return 0;
				}
				return _packet.ReadVariableUint64();
			}

			std::uint32_t ReadNumber32() {
				std::uint64_t value = ReadNumber();
				if (value > UINT32_MAX) {
					_isValid = false;
					return 0;
				}
				return std::uint32_t(value);
			}

			String ReadText(std::uint32_t maxLength) {
				std::uint32_t length = ReadNumber32();
				if (!_isValid || length > maxLength || std::int64_t(length) > GetRemaining()) {
					_isValid = false;
					return {};
				}
				String text{NoInit, length};
				_packet.Read(text.data(), length);
				return text;
			}

			std::uint32_t ReadCount(std::uint32_t maxCount) {
				std::uint32_t count = ReadNumber32();
				// Nothing takes less than a byte, so a small packet can't ask for a lot of memory
				if (!_isValid || count > maxCount || std::int64_t(count) > GetRemaining()) {
					_isValid = false;
					return 0;
				}
				return count;
			}

		private:
			MemoryStream& _packet;
			bool _isValid;
		};

		std::uint32_t GetWrittenCount(std::size_t count)
		{
			return std::uint32_t(std::min<std::size_t>(count, AdminSnapshot::MaxItems));
		}

		void WriteTexts(MemoryStream& packet, const SmallVectorImpl<String>& texts)
		{
			// The last ones are the most interesting ones
			std::uint32_t count = GetWrittenCount(texts.size());
			packet.WriteVariableUint32(count);
			for (std::size_t i = texts.size() - count; i < texts.size(); i++) {
				WriteText(packet, texts[i], AdminSnapshot::MaxTextLength);
			}
		}

		void ReadTexts(Reader& reader, SmallVectorImpl<String>& texts)
		{
			std::uint32_t count = reader.ReadCount(AdminSnapshot::MaxItems);
			for (std::uint32_t i = 0; i < count && reader.IsValid(); i++) {
				texts.push_back(reader.ReadText(AdminSnapshot::MaxTextLength));
			}
		}
	}

	AdminAction::AdminAction()
		: Type(AdminActionType::None), DurationSecs(0), Value(0)
	{
	}

	AdminAction::AdminAction(AdminActionType type, StringView target, StringView text, std::int64_t durationSecs, std::uint8_t value)
		: Type(type), Target(target), Text(text), DurationSecs(durationSecs), Value(value)
	{
	}

	AdminRights AdminAction::GetRequiredRights() const
	{
		switch (Type) {
			case AdminActionType::Message:
			case AdminActionType::Mute:
			case AdminActionType::Unmute:
			case AdminActionType::SetTeam:
			case AdminActionType::Kill:
			case AdminActionType::Kick:
			case AdminActionType::FocusSpectators:
			case AdminActionType::Announce:
				return AdminRights::Players;
			case AdminActionType::BanPlayer:
			case AdminActionType::BanAddress:
			case AdminActionType::Unban:
			case AdminActionType::AddToWhitelist:
			case AdminActionType::RemoveFromWhitelist:
			case AdminActionType::EditAccess:
				return AdminRights::Bans;
			case AdminActionType::ChangeRound:
			case AdminActionType::RestartRound:
			case AdminActionType::NextRound:
			case AdminActionType::SkipCountdown:
			case AdminActionType::CancelPoll:
			case AdminActionType::PlayEntry:
				return AdminRights::Rounds;
			case AdminActionType::GetLevels:
			case AdminActionType::GetMutators:
				// Titles of the levels are shown in the playlist
				return AdminRights::ViewConfig;
			case AdminActionType::ChangeConfig:
			case AdminActionType::GetLevelInfo:
			case AdminActionType::GetPreset:
			case AdminActionType::SavePreset:
			case AdminActionType::RenamePreset:
			case AdminActionType::RemovePreset:
				return AdminRights::Config;
			case AdminActionType::InstallPack:
			case AdminActionType::RemovePack:
			case AdminActionType::CancelPackTask:
				return AdminRights::Packs;
			default:
				// Also anything that would be forgotten here
				return AdminRights::All;
		}
	}

	bool AdminAction::IsAllowed(AdminRights rights) const
	{
		// A level can be chosen also for the running round
		return (HasAdminRights(rights, GetRequiredRights()) || ((Type == AdminActionType::GetLevels || Type == AdminActionType::GetLevelInfo || Type == AdminActionType::GetMutators) && HasAdminRights(rights, AdminRights::Rounds)));
	}

	std::uint32_t AdminAction::GetMaxTextLength() const
	{
		switch (Type) {
			case AdminActionType::ChangeConfig:
			case AdminActionType::ChangeRound:
			case AdminActionType::SavePreset:
			case AdminActionType::EditAccess:
			case AdminActionType::EditAdmin: return MaxDataLength;
			default: return MaxTextLength;
		}
	}

	void AdminAction::Write(MemoryStream& packet) const
	{
		packet.WriteValue<std::uint8_t>(std::uint8_t(Type));
		WriteText(packet, Target, MaxTargetLength);
		WriteText(packet, Text, GetMaxTextLength());
		packet.WriteVariableUint64(std::uint64_t(std::max<std::int64_t>(DurationSecs, 0)));
		packet.WriteValue<std::uint8_t>(Value);
	}

	bool AdminAction::TryRead(MemoryStream& packet, AdminAction& action)
	{
		Reader reader(packet);
		action.Type = reader.ReadEnum<AdminActionType>();
		action.Target = reader.ReadText(MaxTargetLength);
		action.Text = reader.ReadText(action.GetMaxTextLength());
		std::uint64_t durationSecs = reader.ReadNumber();
		action.DurationSecs = std::int64_t(std::min(durationSecs, MaxDurationSecs));
		action.Value = reader.ReadByte();
		return (reader.IsValid() && reader.GetRemaining() == 0 && action.Type != AdminActionType::None);
	}

	AdminEntryEdit::AdminEntryEdit()
		: DurationSecs(KeepDuration)
	{
	}

	String AdminEntryEdit::ToData() const
	{
		MemoryStream packet(256);
		WriteText(packet, Key, AdminAction::MaxTargetLength);
		for (const String* text : { &Name, &Text, &PreviousName, &PreviousText }) {
			WriteText(packet, *text, AdminSnapshot::MaxTextLength);
		}
		// Zero is KeepDuration
		packet.WriteVariableUint64(std::uint64_t(std::max<std::int64_t>(DurationSecs, KeepDuration) + 1));
		return String(reinterpret_cast<const char*>(packet.GetBuffer()), std::size_t(packet.GetSize()));
	}

	bool AdminEntryEdit::TryFromData(StringView data, AdminEntryEdit& edit)
	{
		MemoryStream packet(arrayView(reinterpret_cast<const std::uint8_t*>(data.data()), data.size()));
		Reader reader(packet);
		edit.Key = reader.ReadText(AdminAction::MaxTargetLength);
		for (String* text : { &edit.Name, &edit.Text, &edit.PreviousName, &edit.PreviousText }) {
			*text = reader.ReadText(AdminSnapshot::MaxTextLength);
		}
		edit.DurationSecs = std::int64_t(std::min(reader.ReadNumber(), MaxDurationSecs + 1)) - 1;
		return (reader.IsValid() && reader.GetRemaining() == 0);
	}

	AdminPlayer::AdminPlayer()
		: Rights(AdminRights::None), PlayerIndex(0), Team(UINT8_MAX), Character(0), Flags(0), PingMs(0), IdleSecs(0), Points(0),
			Kills(0), Deaths(0), Health(0), MaxHealth(0), SuspicionPercent(0), LeftSecs(0)
	{
	}

	AdminListItem::AdminListItem()
		: Type(Kind::BannedPlayer), SecsLeft(0), Value(0)
	{
	}

	AdminOverview::AdminOverview()
		: UptimeSecs(0), ReceivedBytes(0), SentBytes(0), FrameTimeUs(0), PlayerCount(0), MaxPlayerCount(0), RoundState(0),
			RoundSecsLeft(0), PlaylistPosition(0), PlaylistCount(0), IsPrivate(false)
	{
	}

	AdminRound::AdminRound()
		: State(0), SecsLeft(0), PlaylistEntry(0), HasNextOptions(false), HasPoll(false)
	{
	}

	AdminPack::AdminPack()
		: Size(0), LevelCount(0), EpisodeCount(0), MissingCount(0), PlaylistCount(0), HasScripts(false), IsPlayed(false)
	{
	}

	AdminPackState::AdminPackState()
		: IsAvailable(false), MaxUploadSize(0), Task(AdminPackTask::None), TaskPercent(0), LastNumber(0), LastResult(AdminPackResult::Success)
	{
	}

	AdminUpload::AdminUpload()
		: Number(0), Step(AdminUploadStep::Begin), Position(0)
	{
	}

	void AdminUpload::Write(MemoryStream& packet) const
	{
		packet.WriteVariableUint32(Number);
		packet.WriteValue<std::uint8_t>(std::uint8_t(Step));
		WriteText(packet, Name, MaxNameLength);
		packet.WriteVariableUint64(Position);
		if (!Data.empty()) {
			packet.Write(Data.data(), std::int64_t(Data.size()));
		}
	}

	bool AdminUpload::TryRead(ArrayView<const std::uint8_t> data, AdminUpload& upload)
	{
		MemoryStream packet(data);
		Reader reader(packet);
		upload.Number = reader.ReadNumber32();
		upload.Step = reader.ReadEnum<AdminUploadStep>();
		upload.Name = reader.ReadText(MaxNameLength);
		upload.Position = reader.ReadNumber();
		if (!reader.IsValid()) {
			return false;
		}
		upload.Data = data.exceptPrefix(std::size_t(packet.GetPosition()));
		switch (upload.Step) {
			case AdminUploadStep::Data: return (!upload.Data.empty() && upload.Data.size() <= MaxDataSize);
			case AdminUploadStep::End: return (upload.Data.size() == HashSize);
			default: return upload.Data.empty();
		}
	}

	void AdminUploadStatus::Write(MemoryStream& packet) const
	{
		packet.WriteVariableUint32(Number);
		packet.WriteValue<std::uint8_t>(std::uint8_t(Result));
		packet.WriteValue<std::uint8_t>(IsDone ? 1 : 0);
		packet.WriteVariableUint64(ReceivedBytes);
	}

	bool AdminUploadStatus::TryRead(MemoryStream& packet, AdminUploadStatus& status)
	{
		Reader reader(packet);
		status.Number = reader.ReadNumber32();
		status.Result = reader.ReadEnum<AdminActionResult>();
		status.IsDone = (reader.ReadByte() != 0);
		status.ReceivedBytes = reader.ReadNumber();
		return (reader.IsValid() && reader.GetRemaining() == 0);
	}

	String AdminLevel::ToText(ArrayView<const AdminLevel> levels)
	{
		std::size_t size = 0;
		for (const AdminLevel& level : levels) {
			size += level.Name.size() + level.Title.size() + 4;
		}
		String text{NoInit, size};
		char* target = text.data();
		for (const AdminLevel& level : levels) {
			std::memcpy(target, level.Name.data(), level.Name.size());
			target += level.Name.size();
			*target++ = '\t';
			*target++ = char('0' + (level.Flags & 0x07));
			*target++ = '\t';
			std::memcpy(target, level.Title.data(), level.Title.size());
			target += level.Title.size();
			*target++ = '\n';
		}
		return text;
	}

	void AdminLevel::FromText(StringView text, SmallVectorImpl<AdminLevel>& levels)
	{
		levels.clear();
		while (!text.empty()) {
			auto line = text.partition('\n');
			auto parts = line[0].partition('\t');
			auto rest = parts[2].partition('\t');
			if (!parts[0].empty()) {
				std::uint8_t flags = (rest[0].size() == 1 && rest[0][0] >= '0' && rest[0][0] <= '7' ? std::uint8_t(rest[0][0] - '0') : 0);
				levels.push_back(AdminLevel{ parts[0], rest[2], flags });
			}
			text = line[2];
		}
	}

	StringView AdminMutator::GetDisplayName() const
	{
		if (!Title.empty()) {
			return Title;
		}
		StringView found = Name.findLast('/');
		return (found != nullptr ? Name.suffix(found.end()) : StringView(Name));
	}

	String AdminMutator::ToText(ArrayView<const AdminMutator> mutators)
	{
		JsonWriter writer;
		writer.BeginArray();
		for (const AdminMutator& mutator : mutators) {
			writer.BeginObject();
			writer.Write("Name"_s, mutator.Name);
			if (!mutator.Title.empty()) {
				writer.Write("Title"_s, mutator.Title);
			}
			if (!mutator.Description.empty()) {
				writer.Write("Description"_s, mutator.Description);
			}
			if (!mutator.Source.empty()) {
				writer.Write("Source"_s, mutator.Source);
			}
			writer.EndObject();
		}
		writer.EndArray();
		return writer.ToString();
	}

	void AdminMutator::FromText(StringView text, SmallVectorImpl<AdminMutator>& mutators)
	{
		mutators.clear();
		JsonValue list;
		if (!JsonValue::Parse(text, list, JsonReadFlags::Relaxed) || !list.IsArray()) {
			return;
		}
		for (const JsonValue& item : list.GetElements()) {
			StringView name = item.GetString("Name"_s);
			if (!name.empty()) {
				mutators.push_back({ name, item.GetString("Title"_s), item.GetString("Description"_s), item.GetString("Source"_s) });
			}
		}
	}

	String AdminLevelInfo::ToData() const
	{
		MemoryStream packet(256 + std::int64_t(Preview.size()));
		for (const String* text : { &Title, &Author, &TileSet, &Music, &NextLevel, &Script }) {
			WriteText(packet, *text, AdminSnapshot::MaxTextLength);
		}
		// A part of a picture would be of no use
		StringView preview = (Preview.size() <= MaxPreviewSize ? StringView(Preview) : StringView());
		packet.WriteVariableUint32(std::uint32_t(preview.size()));
		if (!preview.empty()) {
			packet.Write(preview.data(), std::int64_t(preview.size()));
		}
		return String(reinterpret_cast<const char*>(packet.GetBuffer()), std::size_t(packet.GetSize()));
	}

	bool AdminLevelInfo::TryFromData(StringView data, AdminLevelInfo& info)
	{
		MemoryStream packet(arrayView(reinterpret_cast<const std::uint8_t*>(data.data()), data.size()));
		Reader reader(packet);
		for (String* text : { &info.Title, &info.Author, &info.TileSet, &info.Music, &info.NextLevel, &info.Script }) {
			*text = reader.ReadText(AdminSnapshot::MaxTextLength);
		}
		info.Preview = reader.ReadText(MaxPreviewSize);
		return (reader.IsValid() && reader.GetRemaining() == 0);
	}

	AdminSnapshot::AdminSnapshot()
		: Page(AdminPage::None), TeamCount(0), ConfigRevision(0)
	{
	}

	void AdminSnapshot::Write(MemoryStream& packet) const
	{
		packet.WriteValue<std::uint8_t>(std::uint8_t(Page));
		switch (Page) {
			case AdminPage::Overview: {
				WriteText(packet, Overview.ServerName, MaxTextLength);
				WriteTexts(packet, Overview.Endpoints);
				WriteText(packet, Overview.Version, MaxTextLength);
				WriteText(packet, Overview.LevelName, MaxTextLength);
				WriteText(packet, Overview.GameMode, MaxTextLength);
				WriteText(packet, Overview.ConfigPath, MaxTextLength);
				std::uint32_t warningCount = GetWrittenCount(Overview.Warnings.size());
				packet.WriteVariableUint32(warningCount);
				for (std::uint32_t i = 0; i < warningCount; i++) {
					packet.WriteValue<std::uint8_t>(std::uint8_t(Overview.Warnings[i].Type));
					WriteText(packet, Overview.Warnings[i].Text, MaxTextLength);
				}
				packet.WriteVariableUint64(Overview.UptimeSecs);
				packet.WriteVariableUint64(Overview.ReceivedBytes);
				packet.WriteVariableUint64(Overview.SentBytes);
				packet.WriteVariableUint32(Overview.FrameTimeUs);
				packet.WriteVariableUint32(Overview.PlayerCount);
				packet.WriteVariableUint32(Overview.MaxPlayerCount);
				packet.WriteValue<std::uint8_t>(Overview.RoundState);
				packet.WriteVariableUint32(Overview.RoundSecsLeft);
				packet.WriteVariableUint32(Overview.PlaylistPosition);
				packet.WriteVariableUint32(Overview.PlaylistCount);
				packet.WriteValue<std::uint8_t>(Overview.IsPrivate ? 1 : 0);
				break;
			}
			case AdminPage::Players: {
				packet.WriteValue<std::uint8_t>(TeamCount);
				std::uint32_t count = GetWrittenCount(Players.size());
				packet.WriteVariableUint32(count);
				for (std::uint32_t i = 0; i < count; i++) {
					const AdminPlayer& player = Players[i];
					WriteText(packet, player.UniquePlayerId, MaxTextLength);
					WriteText(packet, player.Name, MaxTextLength);
					WriteText(packet, player.Address, MaxTextLength);
					packet.WriteVariableUint32(std::uint32_t(player.Rights));
					packet.WriteVariableUint32(player.PlayerIndex);
					packet.WriteValue<std::uint8_t>(player.Team);
					packet.WriteValue<std::uint8_t>(player.Character);
					packet.WriteValue<std::uint8_t>(player.Flags);
					packet.WriteVariableUint32(player.PingMs);
					packet.WriteVariableUint32(player.IdleSecs);
					packet.WriteVariableUint32(player.Points);
					packet.WriteVariableUint32(player.Kills);
					packet.WriteVariableUint32(player.Deaths);
					packet.WriteVariableUint32(player.Health);
					packet.WriteVariableUint32(player.MaxHealth);
					packet.WriteVariableUint32(player.SuspicionPercent);
					packet.WriteVariableUint32(player.LeftSecs);
				}
				break;
			}
			case AdminPage::Bans:
			case AdminPage::Admins: {
				std::uint32_t count = GetWrittenCount(Items.size());
				packet.WriteVariableUint32(count);
				for (std::uint32_t i = 0; i < count; i++) {
					const AdminListItem& item = Items[i];
					packet.WriteValue<std::uint8_t>(std::uint8_t(item.Type));
					WriteText(packet, item.Key, MaxTextLength);
					WriteText(packet, item.Name, MaxTextLength);
					WriteText(packet, item.Text, MaxTextLength);
					WriteText(packet, item.By, MaxTextLength);
					packet.WriteVariableUint64(std::uint64_t(std::max<std::int64_t>(item.SecsLeft, 0)));
					packet.WriteVariableUint32(item.Value);
				}
				break;
			}
			case AdminPage::Log: {
				WriteTexts(packet, LogLines);
				break;
			}
			case AdminPage::Round:
			case AdminPage::Playlist: {
				WriteText(packet, Round.LevelName, MaxTextLength);
				WriteText(packet, Round.Options, AdminAction::MaxDataLength);
				WriteText(packet, Round.SavedOptions, AdminAction::MaxDataLength);
				packet.WriteValue<std::uint8_t>(Round.State);
				packet.WriteVariableUint32(Round.SecsLeft);
				packet.WriteVariableUint32(Round.PlaylistEntry);
				packet.WriteValue<std::uint8_t>((Round.HasNextOptions ? 0x01 : 0) | (Round.HasPoll ? 0x02 : 0));
				std::uint32_t count = GetWrittenCount(Presets.size());
				packet.WriteVariableUint32(count);
				for (std::uint32_t i = 0; i < count; i++) {
					WriteText(packet, Presets[i].Name, MaxTextLength);
					packet.WriteVariableUint32(Presets[i].EntryCount);
					packet.WriteValue<std::uint8_t>(Presets[i].IsIncluded ? 1 : 0);
				}
				break;
			}
			case AdminPage::Announcements: {
				std::uint32_t count = GetWrittenCount(Announcements.size());
				packet.WriteVariableUint32(count);
				for (std::uint32_t i = 0; i < count; i++) {
					WriteText(packet, Announcements[i].Message, MaxTextLength);
					packet.WriteVariableUint32(Announcements[i].SecsLeft);
					packet.WriteValue<std::uint8_t>(Announcements[i].IsOnce ? 1 : 0);
				}
				break;
			}
			case AdminPage::Packs: {
				std::uint32_t count = GetWrittenCount(LevelPacks.Packs.size());
				packet.WriteVariableUint32(count);
				for (std::uint32_t i = 0; i < count; i++) {
					const AdminPack& pack = LevelPacks.Packs[i];
					WriteText(packet, pack.Id, MaxTextLength);
					WriteText(packet, pack.Title, MaxTextLength);
					WriteText(packet, pack.Authors, MaxTextLength);
					packet.WriteVariableUint64(pack.Size);
					packet.WriteVariableUint32(pack.LevelCount);
					packet.WriteVariableUint32(pack.EpisodeCount);
					packet.WriteVariableUint32(pack.MissingCount);
					packet.WriteVariableUint32(pack.PlaylistCount);
					packet.WriteValue<std::uint8_t>((pack.HasScripts ? 0x01 : 0) | (pack.IsPlayed ? 0x02 : 0));
				}
				count = GetWrittenCount(LevelPacks.Archives.size());
				packet.WriteVariableUint32(count);
				for (std::uint32_t i = 0; i < count; i++) {
					WriteText(packet, LevelPacks.Archives[i].Name, MaxTextLength);
					packet.WriteVariableUint64(LevelPacks.Archives[i].Size);
				}
				packet.WriteValue<std::uint8_t>(LevelPacks.IsAvailable ? 1 : 0);
				packet.WriteVariableUint64(LevelPacks.MaxUploadSize);
				packet.WriteValue<std::uint8_t>(std::uint8_t(LevelPacks.Task));
				WriteText(packet, LevelPacks.TaskName, MaxTextLength);
				packet.WriteValue<std::uint8_t>(LevelPacks.TaskPercent);
				packet.WriteVariableUint32(LevelPacks.LastNumber);
				packet.WriteValue<std::uint8_t>(std::uint8_t(LevelPacks.LastResult));
				WriteText(packet, LevelPacks.LastName, MaxTextLength);
				break;
			}
			default: break;
		}

		if (UsesConfiguration(Page)) {
			packet.WriteVariableUint64(ConfigRevision);
			WriteText(packet, Config, MaxConfigLength);
		}
	}

	bool AdminSnapshot::TryRead(MemoryStream& packet, AdminSnapshot& snapshot)
	{
		snapshot = AdminSnapshot();
		Reader reader(packet);
		snapshot.Page = reader.ReadEnum<AdminPage>();
		switch (snapshot.Page) {
			case AdminPage::Overview: {
				AdminOverview& overview = snapshot.Overview;
				overview.ServerName = reader.ReadText(MaxTextLength);
				ReadTexts(reader, overview.Endpoints);
				overview.Version = reader.ReadText(MaxTextLength);
				overview.LevelName = reader.ReadText(MaxTextLength);
				overview.GameMode = reader.ReadText(MaxTextLength);
				overview.ConfigPath = reader.ReadText(MaxTextLength);
				std::uint32_t warningCount = reader.ReadCount(MaxItems);
				for (std::uint32_t i = 0; i < warningCount && reader.IsValid(); i++) {
					AdminWarning& warning = overview.Warnings.emplace_back();
					warning.Type = reader.ReadEnum<AdminWarningType>();
					warning.Text = reader.ReadText(MaxTextLength);
				}
				overview.UptimeSecs = reader.ReadNumber();
				overview.ReceivedBytes = reader.ReadNumber();
				overview.SentBytes = reader.ReadNumber();
				overview.FrameTimeUs = reader.ReadNumber32();
				overview.PlayerCount = reader.ReadNumber32();
				overview.MaxPlayerCount = reader.ReadNumber32();
				overview.RoundState = reader.ReadByte();
				overview.RoundSecsLeft = reader.ReadNumber32();
				overview.PlaylistPosition = reader.ReadNumber32();
				overview.PlaylistCount = reader.ReadNumber32();
				overview.IsPrivate = (reader.ReadByte() != 0);
				break;
			}
			case AdminPage::Players: {
				snapshot.TeamCount = reader.ReadByte();
				std::uint32_t count = reader.ReadCount(MaxItems);
				for (std::uint32_t i = 0; i < count && reader.IsValid(); i++) {
					AdminPlayer& player = snapshot.Players.emplace_back();
					player.UniquePlayerId = reader.ReadText(MaxTextLength);
					player.Name = reader.ReadText(MaxTextLength);
					player.Address = reader.ReadText(MaxTextLength);
					player.Rights = AdminRights(reader.ReadNumber32()) & AdminRights::All;
					player.PlayerIndex = reader.ReadNumber32();
					player.Team = reader.ReadByte();
					player.Character = reader.ReadByte();
					player.Flags = reader.ReadByte();
					player.PingMs = reader.ReadNumber32();
					player.IdleSecs = reader.ReadNumber32();
					player.Points = reader.ReadNumber32();
					player.Kills = reader.ReadNumber32();
					player.Deaths = reader.ReadNumber32();
					player.Health = reader.ReadNumber32();
					player.MaxHealth = reader.ReadNumber32();
					player.SuspicionPercent = reader.ReadNumber32();
					player.LeftSecs = reader.ReadNumber32();
				}
				break;
			}
			case AdminPage::Bans:
			case AdminPage::Admins: {
				std::uint32_t count = reader.ReadCount(MaxItems);
				for (std::uint32_t i = 0; i < count && reader.IsValid(); i++) {
					AdminListItem& item = snapshot.Items.emplace_back();
					item.Type = reader.ReadEnum<AdminListItem::Kind>();
					item.Key = reader.ReadText(MaxTextLength);
					item.Name = reader.ReadText(MaxTextLength);
					item.Text = reader.ReadText(MaxTextLength);
					item.By = reader.ReadText(MaxTextLength);
					item.SecsLeft = std::int64_t(std::min<std::uint64_t>(reader.ReadNumber(), INT64_MAX));
					item.Value = reader.ReadNumber32();
				}
				break;
			}
			case AdminPage::Log: {
				ReadTexts(reader, snapshot.LogLines);
				break;
			}
			case AdminPage::Round:
			case AdminPage::Playlist: {
				AdminRound& round = snapshot.Round;
				round.LevelName = reader.ReadText(MaxTextLength);
				round.Options = reader.ReadText(AdminAction::MaxDataLength);
				round.SavedOptions = reader.ReadText(AdminAction::MaxDataLength);
				round.State = reader.ReadByte();
				round.SecsLeft = reader.ReadNumber32();
				round.PlaylistEntry = reader.ReadNumber32();
				std::uint8_t flags = reader.ReadByte();
				round.HasNextOptions = ((flags & 0x01) != 0);
				round.HasPoll = ((flags & 0x02) != 0);
				std::uint32_t count = reader.ReadCount(MaxItems);
				for (std::uint32_t i = 0; i < count && reader.IsValid(); i++) {
					AdminPreset& preset = snapshot.Presets.emplace_back();
					preset.Name = reader.ReadText(MaxTextLength);
					preset.EntryCount = reader.ReadNumber32();
					preset.IsIncluded = (reader.ReadByte() != 0);
				}
				break;
			}
			case AdminPage::Announcements: {
				std::uint32_t count = reader.ReadCount(MaxItems);
				for (std::uint32_t i = 0; i < count && reader.IsValid(); i++) {
					AdminAnnouncement& announcement = snapshot.Announcements.emplace_back();
					announcement.Message = reader.ReadText(MaxTextLength);
					announcement.SecsLeft = reader.ReadNumber32();
					announcement.IsOnce = (reader.ReadByte() != 0);
				}
				break;
			}
			case AdminPage::Packs: {
				AdminPackState& state = snapshot.LevelPacks;
				std::uint32_t count = reader.ReadCount(MaxItems);
				for (std::uint32_t i = 0; i < count && reader.IsValid(); i++) {
					AdminPack& pack = state.Packs.emplace_back();
					pack.Id = reader.ReadText(MaxTextLength);
					pack.Title = reader.ReadText(MaxTextLength);
					pack.Authors = reader.ReadText(MaxTextLength);
					pack.Size = reader.ReadNumber();
					pack.LevelCount = reader.ReadNumber32();
					pack.EpisodeCount = reader.ReadNumber32();
					pack.MissingCount = reader.ReadNumber32();
					pack.PlaylistCount = reader.ReadNumber32();
					std::uint8_t flags = reader.ReadByte();
					pack.HasScripts = ((flags & 0x01) != 0);
					pack.IsPlayed = ((flags & 0x02) != 0);
				}
				count = reader.ReadCount(MaxItems);
				for (std::uint32_t i = 0; i < count && reader.IsValid(); i++) {
					AdminPackArchive& archive = state.Archives.emplace_back();
					archive.Name = reader.ReadText(MaxTextLength);
					archive.Size = reader.ReadNumber();
				}
				state.IsAvailable = (reader.ReadByte() != 0);
				state.MaxUploadSize = reader.ReadNumber();
				state.Task = reader.ReadEnum<AdminPackTask>();
				state.TaskName = reader.ReadText(MaxTextLength);
				state.TaskPercent = std::min<std::uint8_t>(reader.ReadByte(), 100);
				state.LastNumber = reader.ReadNumber32();
				state.LastResult = reader.ReadEnum<AdminPackResult>();
				state.LastName = reader.ReadText(MaxTextLength);
				break;
			}
			default: break;
		}

		if (UsesConfiguration(snapshot.Page)) {
			snapshot.ConfigRevision = reader.ReadNumber();
			snapshot.Config = reader.ReadText(MaxConfigLength);
		}

		if (!reader.IsValid() || reader.GetRemaining() != 0) {
			snapshot = AdminSnapshot();
			return false;
		}
		return true;
	}

	AdminRights GetRequiredRights(AdminPage page)
	{
		switch (page) {
			case AdminPage::Players: return AdminRights::ViewPlayers;
			case AdminPage::Bans: return AdminRights::Bans;
			case AdminPage::Admins:
			case AdminPage::Log: return AdminRights::All;
			case AdminPage::Round: return AdminRights::Rounds;
			case AdminPage::Playlist:
			case AdminPage::Options:
			case AdminPage::Announcements: return AdminRights::ViewConfig;
			case AdminPage::Packs: return AdminRights::Packs;
			// Everybody who can open the panel
			default: return AdminRights::None;
		}
	}

	bool CanOpenAdminPage(AdminRights rights, AdminPage page)
	{
		return ((rights & ~AdminRights::Spectate) != AdminRights::None && HasAdminRights(rights, GetRequiredRights(page)));
	}

	bool UsesConfiguration(AdminPage page)
	{
		return (page == AdminPage::Playlist || page == AdminPage::Options || page == AdminPage::Announcements);
	}
}

#endif
