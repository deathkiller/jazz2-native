#include "ServerConfigDraft.h"

#if defined(WITH_MULTIPLAYER)

#include "MutatorCatalog.h"
#include "Announcement.h"

#include <algorithm>

#include <Base/Format.h>
#include <Core/Json/JsonWriter.h>

using namespace Death;
using namespace Death::Containers::Literals;
using namespace Death::Json;

namespace Jazz2::Multiplayer
{
	namespace
	{
		// Equal values always give the same text, whatever the order of their members is and however their numbers are written
		void WriteSorted(JsonWriter& writer, const JsonValue& value)
		{
			std::int64_t number;
			if (value.IsObject()) {
				auto members = value.GetMembers();
				SmallVector<std::size_t, 16> order;
				for (std::size_t i = 0; i < members.size(); i++) {
					order.push_back(i);
				}
				std::stable_sort(order.begin(), order.end(), [&members](std::size_t a, std::size_t b) {
					return (members[a].Name < members[b].Name);
				});
				writer.BeginObject();
				for (std::size_t i : order) {
					writer.WriteName(members[i].Name);
					WriteSorted(writer, members[i].Value);
				}
				writer.EndObject();
			} else if (value.IsArray()) {
				writer.BeginArray();
				for (const JsonValue& item : value.GetElements()) {
					WriteSorted(writer, item);
				}
				writer.EndArray();
			} else if (value.TryGet(number)) {
				writer.Write(number);
			} else {
				writer.Write(value);
			}
		}

		bool HasName(const JsonValue& list, StringView name)
		{
			for (const JsonValue& item : list.GetElements()) {
				StringView text;
				if (item.TryGet(text) && text == name) {
					return true;
				}
			}
			return false;
		}

		bool IsList(StringView name)
		{
			return (name == ServerConfigDraft::Playlist || name == ServerConfigDraft::Announcements);
		}

		bool HasItem(ArrayView<const ConfigurationFile> files, StringView name, const JsonValue& item)
		{
			for (const ConfigurationFile& file : files) {
				for (const JsonValue& other : file.Content[name].GetElements()) {
					if (other == item) {
						return true;
					}
				}
			}
			return false;
		}
	}

	bool ServerConfigChange::IsNameValid(StringView name)
	{
		return (ServerOption::Find(name) != nullptr || IsList(name));
	}

	bool ServerConfigChange::IsValueValid(StringView name, const JsonValue& value)
	{
		if (IsList(name)) {
			if (!IsListEditable(name, value)) {
				return false;
			}
			for (const JsonValue& item : value.GetElements()) {
				if (!IsItemValid(name, item)) {
					return false;
				}
			}
			return true;
		}
		const ServerOption* option = ServerOption::Find(name);
		if (option == nullptr || value.AsString().size() > MaxTextLength) {
			return false;
		}
		ServerConfiguration target{};
		return option->Read(value, target);
	}

	bool ServerConfigChange::IsListEditable(StringView name, const JsonValue& value)
	{
		return (IsList(name) && value.IsArray() && value.Size() <= (name == ServerConfigDraft::Playlist ? MaxPlaylistSize : MaxAnnouncements));
	}

	bool ServerConfigChange::IsItemValid(StringView name, const JsonValue& item)
	{
		if (name == ServerConfigDraft::Announcements) {
			Announcement announcement;
			String error;
			return Announcement::TryRead(item, announcement, error);
		}

		StringView levelName = item.GetString("LevelName"_s);
		if (levelName.empty() || levelName.size() > 256) {
			return false;
		}
		for (auto [memberName, value] : item.GetMembers()) {
			if (value.IsNull()) {
				// The same as if it wasn't there
				continue;
			}
			// Anything else written there by hand stays, but it can't be another list
			const ServerOption* option = ServerOption::Find(memberName);
			PlaylistEntry target{};
			if (option != nullptr && option->IsRound() ? !option->Read(value, target) : (value.IsObject() || value.IsArray())) {
				return false;
			}
		}
		return true;
	}

	String ServerConfigChange::GetRevision(StringView name, const JsonValue& value)
	{
		// The server uses a list also if some of its items aren't valid, but no other value that isn't
		if (IsList(name) ? !value.IsArray() : (value.IsNull() || !IsValueValid(name, value))) {
			return {};
		}
		JsonWriter writer;
		WriteSorted(writer, value);
		StringView text = writer.GetText();
		// FNV-1a, it only has to tell apart what two admins wrote
		std::uint64_t hash = 0xcbf29ce484222325ull;
		for (char c : text) {
			hash = (hash ^ std::uint8_t(c)) * 0x100000001b3ull;
		}
		return format("{:x}-{}", hash, std::uint32_t(text.size()));
	}

	String ServerConfigChange::ToText(ArrayView<const ServerConfigChange> changes)
	{
		JsonWriter writer;
		writer.BeginArray();
		for (const ServerConfigChange& change : changes) {
			writer.BeginObject();
			writer.Write("Name"_s, change.Name);
			if (!change.BaseRevision.empty()) {
				writer.Write("Base"_s, change.BaseRevision);
			}
			if (!change.Value.IsNull()) {
				writer.Write("Value"_s, change.Value);
			}
			writer.EndObject();
		}
		writer.EndArray();
		return writer.ToString();
	}

	bool ServerConfigChange::TryFromText(StringView text, SmallVectorImpl<ServerConfigChange>& changes, ArrayView<const ConfigurationFile> files)
	{
		changes.clear();
		JsonValue list;
		if (!JsonValue::Parse(text, list, JsonReadFlags::Relaxed) || !list.IsArray()) {
			return false;
		}
		for (const JsonValue& item : list.GetElements()) {
			StringView name;
			if (!item.TryGet("Name"_s, name) || !IsNameValid(name)) {
				return false;
			}
			for (const ServerConfigChange& change : changes) {
				if (change.Name == name) {
					return false;
				}
			}
			const JsonValue& value = item["Value"_s];
			if (!value.IsNull() && !IsValueValid(name, value)) {
				if (files.empty() || !IsListEditable(name, value)) {
					return false;
				}
				for (const JsonValue& listItem : value.GetElements()) {
					if (!IsItemValid(name, listItem) && !HasItem(files, name, listItem)) {
						return false;
					}
				}
			}
			changes.push_back(ServerConfigChange{ name, value, item.GetString("Base"_s) });
		}
		return true;
	}

	ServerConfigDraft::ServerConfigDraft()
		: _revision(0), _version(0), _saved(JsonValue::MakeObject()), _root(JsonValue::MakeObject()), _included(JsonValue::MakeObject()), _defaults(JsonValue::MakeObject()),
			_origins(JsonValue::MakeObject()), _secrets(JsonValue::MakeArray()), _rootSecrets(JsonValue::MakeArray()), _tooLong(JsonValue::MakeArray()),
			_countedVersion(0), _changeCount(0)
	{
	}

	const JsonValue& ServerConfigDraft::GetMember(const JsonValue& value, StringView name)
	{
		return value[name];
	}

	String ServerConfigDraft::Describe(ArrayView<const ConfigurationFile> files, bool reforgedGameplay)
	{
		JsonValue root = JsonValue::MakeObject(), included = JsonValue::MakeObject(), origins = JsonValue::MakeObject(), defaults = JsonValue::MakeObject();
		JsonValue secrets = JsonValue::MakeArray(), rootSecrets = JsonValue::MakeArray(), paths = JsonValue::MakeArray(), tooLong = JsonValue::MakeArray();

		for (std::size_t i = 0; i < files.size(); i++) {
			const ConfigurationFile& file = files[i];
			bool isRoot = (i + 1 == files.size());
			if (!isRoot) {
				paths.Append(file.Path);
			}

			auto addValue = [&](StringView name) {
				const JsonValue& value = GetMember(file.Content, name);
				if (value.IsNull() || !ServerConfigChange::IsValueValid(name, value)) {
					return;
				}
				(isRoot ? root : included).Set(name, value);
				if (!isRoot) {
					origins.Set(name, file.Path);
				}
			};
			for (const ServerOption& option : ServerOption::GetAll()) {
				if (option.HasFlag(ServerOptionFlags::Secret)) {
					// One the server ignores is the same as none, an empty one removes what the previous file sets
					ServerConfiguration target{};
					if (option.Read(GetMember(file.Content, option.Name), target)) {
						JsonValue others = JsonValue::MakeArray();
						for (const JsonValue& item : secrets.GetElements()) {
							if (item.AsString() != option.Name) {
								others.Append(item);
							}
						}
						JsonValue value;
						option.Write(target, value);
						if (!value.AsString().empty()) {
							others.Append(option.Name);
						}
						secrets = Death::move(others);
						if (isRoot) {
							rootSecrets.Append(option.Name);
						} else {
							origins.Set(option.Name, file.Path);
						}
					}
					continue;
				}
				addValue(option.Name);
				if (!isRoot && option.Name == "ReforgedGameplay"_s && file.Content.Contains("ReforgedGameplay"_s)) {
					// It follows the last one of them
					included.Remove("AllowLedgeClimb"_s);
				}
			}
			for (StringView name : { Playlist, Announcements }) {
				const JsonValue& value = GetMember(file.Content, name);
				if (!value.IsArray()) {
					continue;
				}
				// It replaces the one of the previous file, whether it can be edited or not
				JsonValue others = JsonValue::MakeArray();
				for (const JsonValue& item : tooLong.GetElements()) {
					if (item.AsString() != name) {
						others.Append(item);
					}
				}
				tooLong = Death::move(others);
				if (ServerConfigChange::IsListEditable(name, value)) {
					(isRoot ? root : included).Set(name, value);
				} else {
					tooLong.Append(name);
					included.Remove(name);
				}
				if (!isRoot) {
					origins.Set(name, file.Path);
				}
			}
		}

		ServerConfiguration defaultConfig{};
		ServerOption::SetDefaults(defaultConfig, reforgedGameplay);
		for (const ServerOption& option : ServerOption::GetAll()) {
			JsonValue value;
			option.Write(defaultConfig, value);
			if (!value.IsNull() && !option.HasFlag(ServerOptionFlags::Secret)) {
				defaults.Set(option.Name, Death::move(value));
			}
		}

		// Also with null members, so an item of a list is still the same once it's sent back
		JsonWriter writer;
		writer.BeginObject();
		writer.Write("Root"_s, root);
		writer.Write("Included"_s, included);
		writer.Write("Origins"_s, origins);
		writer.Write("Defaults"_s, defaults);
		writer.Write("Secrets"_s, secrets);
		writer.Write("RootSecrets"_s, rootSecrets);
		writer.Write("TooLong"_s, tooLong);
		writer.Write("Files"_s, paths);
		writer.EndObject();
		return writer.ToString();
	}

	bool ServerConfigDraft::Load(StringView text, std::uint64_t revision)
	{
		JsonValue doc;
		if (!JsonValue::Parse(text, doc, JsonReadFlags::Relaxed) || !doc.IsObject()) {
			return false;
		}
		for (StringView name : { "Root"_s, "Included"_s, "Origins"_s, "Defaults"_s }) {
			if (!doc[name].IsObject()) {
				return false;
			}
		}
		// The server can be anybody's, pages get only values the options can really have
		for (StringView name : { "Root"_s, "Included"_s, "Defaults"_s }) {
			JsonValue values = JsonValue::MakeObject();
			for (auto [key, value] : doc[name].GetMembers()) {
				const ServerOption* option = ServerOption::Find(key);
				// Lists can hold anything, what isn't valid in them is only shown
				if (option != nullptr ? !option->HasFlag(ServerOptionFlags::Secret) && ServerConfigChange::IsValueValid(key, value) : ServerConfigChange::IsListEditable(key, value)) {
					values.Set(key, value);
				}
			}
			doc.Set(name, Death::move(values));
		}
		for (StringView name : { "Secrets"_s, "RootSecrets"_s, "TooLong"_s, "Files"_s }) {
			if (!doc[name].IsArray()) {
				doc.Set(name, JsonValue::MakeArray());
			}
		}

		// What was changed here stays, everything else is taken over
		SmallVector<ServerConfigChange, 0> changes;
		GetChanges(changes);
		SmallVector<String, 0> conflicts;
		for (const ServerConfigChange& change : changes) {
			const ServerOption* option = ServerOption::Find(change.Name);
			bool isSecret = (option != nullptr && option->HasFlag(ServerOptionFlags::Secret));
			const JsonValue& value = GetMember(doc["Root"_s], change.Name);
			if (!isSecret && ServerConfigChange::GetRevision(change.Name, value) != change.BaseRevision && value != change.Value) {
				conflicts.push_back(change.Name);
			}
		}
		for (const String& name : _conflicts) {
			// It can't be told apart anymore, but it still wasn't solved
			if (IsChanged(name) && GetMember(doc["Root"_s], name) != GetMember(_root, name)) {
				bool isKnown = false;
				for (const String& conflict : conflicts) {
					isKnown |= (conflict == name);
				}
				if (!isKnown) {
					conflicts.push_back(name);
				}
			}
		}

		_revision = revision;
		_version++;
		_saved = doc["Root"_s];
		_root = _saved;
		_included = doc["Included"_s];
		_defaults = doc["Defaults"_s];
		_origins = doc["Origins"_s];
		_secrets = doc["Secrets"_s];
		_rootSecrets = doc["RootSecrets"_s];
		_tooLong = doc["TooLong"_s];
		_files.clear();
		for (const JsonValue& path : doc["Files"_s].GetElements()) {
			StringView value;
			if (path.TryGet(value)) {
				_files.push_back(value);
			}
		}
		_conflicts = Death::move(conflicts);
		for (const ServerConfigChange& change : changes) {
			if (change.Value.IsNull()) {
				ResetValue(change.Name);
			} else {
				SetValue(change.Name, change.Value);
			}
		}
		return true;
	}

	bool ServerConfigDraft::IsEditable(StringView name) const
	{
		return !HasName(_tooLong, name);
	}

	bool ServerConfigDraft::IsOwn(StringView name) const
	{
		if (const ServerOption* option = ServerOption::Find(name)) {
			if (option->HasFlag(ServerOptionFlags::Secret)) {
				// Null is a removed one
				return (_root.Contains(name) ? !GetMember(_root, name).IsNull() : HasName(_rootSecrets, name));
			}
		}
		return _root.Contains(name);
	}

	const JsonValue& ServerConfigDraft::GetValue(StringView name) const
	{
		const JsonValue& value = GetMember(_root, name);
		return (!value.IsNull() ? value : GetInheritedValue(name));
	}

	const JsonValue& ServerConfigDraft::GetInheritedValue(StringView name) const
	{
		if (name == "AllowLedgeClimb"_s) {
			// It follows the reforged gameplay unless it's set in the same or a later file
			const JsonValue& reforgedGameplay = GetMember(_root, "ReforgedGameplay"_s);
			if (!reforgedGameplay.IsNull()) {
				return reforgedGameplay;
			}
			const JsonValue& included = GetMember(_included, name);
			return (!included.IsNull() ? included : GetInheritedValue("ReforgedGameplay"_s));
		}
		const JsonValue& included = GetMember(_included, name);
		return (!included.IsNull() ? included : GetMember(_defaults, name));
	}

	StringView ServerConfigDraft::GetOrigin(StringView name) const
	{
		if (name == "AllowLedgeClimb"_s && _root.Contains("ReforgedGameplay"_s)) {
			return {};
		}
		return GetMember(_origins, name).AsString();
	}

	bool ServerConfigDraft::IsSecretSet(StringView name) const
	{
		if (_root.Contains(name)) {
			StringView text;
			if (GetMember(_root, name).TryGet(text)) {
				return !text.empty();
			}
			// Removed from the root file, an included one can still have it
			return !GetOrigin(name).empty();
		}
		return HasName(_secrets, name);
	}

	ArrayView<const String> ServerConfigDraft::GetIncludedFiles() const
	{
		return _files;
	}

	void ServerConfigDraft::SetValue(StringView name, const JsonValue& value)
	{
		_root.Set(name, value);
		_version++;
	}

	void ServerConfigDraft::ResetValue(StringView name)
	{
		_version++;
		const ServerOption* option = ServerOption::Find(name);
		if (option != nullptr && option->HasFlag(ServerOptionFlags::Secret) && HasName(_rootSecrets, name)) {
			// It isn't known here what is removed, only that it is
			_root.Set(name, JsonValue());
		} else {
			_root.Remove(name);
		}
	}

	void ServerConfigDraft::Discard()
	{
		_root = _saved;
		_conflicts.clear();
		_version++;
	}

	void ServerConfigDraft::AcceptChanges(ArrayView<const ServerConfigChange> changes)
	{
		for (const ServerConfigChange& change : changes) {
			// A removed secret one stays there as null
			if (change.Value.IsNull() && !(_root.Contains(change.Name) && GetMember(_root, change.Name).IsNull())) {
				_saved.Remove(change.Name);
			} else {
				_saved.Set(change.Name, change.Value);
			}
			for (std::size_t i = 0; i < _conflicts.size(); i++) {
				if (_conflicts[i] == change.Name) {
					_conflicts.erase(&_conflicts[i]);
					break;
				}
			}
		}
		_version++;
	}

	std::uint32_t ServerConfigDraft::GetChangeCount() const
	{
		if (_countedVersion != _version) {
			_countedVersion = _version;
			_changeCount = 0;
			for (const ServerOption& option : ServerOption::GetAll()) {
				_changeCount += (IsChanged(option.Name) ? 1 : 0);
			}
			for (StringView name : { Playlist, Announcements }) {
				_changeCount += (IsChanged(name) ? 1 : 0);
			}
		}
		return _changeCount;
	}

	bool ServerConfigDraft::IsChanged(StringView name) const
	{
		return (_root.Contains(name) != _saved.Contains(name) || GetMember(_root, name) != GetMember(_saved, name));
	}

	bool ServerConfigDraft::HasConflict(StringView name) const
	{
		for (const String& conflict : _conflicts) {
			if (conflict == name) {
				return IsChanged(name);
			}
		}
		return false;
	}

	void ServerConfigDraft::GetChanges(SmallVectorImpl<ServerConfigChange>& changes) const
	{
		changes.clear();
		auto addChange = [&](StringView name) {
			if (IsChanged(name)) {
				changes.push_back(ServerConfigChange{ name, GetMember(_root, name), ServerConfigChange::GetRevision(name, GetMember(_saved, name)) });
			}
		};
		for (const ServerOption& option : ServerOption::GetAll()) {
			addChange(option.Name);
		}
		addChange(Playlist);
		addChange(Announcements);
	}

	void ServerConfigDraft::GetRoundOptions(RoundOptions& round) const
	{
		for (const ServerOption& option : ServerOption::GetAll()) {
			if (option.IsRound()) {
				option.Read(GetValue(option.Name), round);
			}
		}
	}

	void ServerConfigDraft::GetEntryValue(const JsonValue& entry, const ServerOption& option, JsonValue& value) const
	{
		const JsonValue& own = GetMember(entry, option.Name);
		if (!own.IsNull() && option.Type == ServerOptionType::Mutators) {
			// What runs in the round, and what is disabled in it
			RoundOptions inheritedRound{}, ownRound{}, round{};
			option.Read(GetValue(option.Name), inheritedRound);
			option.Read(own, ownRound);
			MutatorCatalog::Combine(inheritedRound.Mutators, ownRound.Mutators, round.Mutators, true);
			option.Write(round, value);
		} else if (!own.IsNull()) {
			value = own;
		} else {
			GetEntryInheritedValue(entry, option, value);
		}
	}

	void ServerConfigDraft::GetEntryInheritedValue(const JsonValue& entry, const ServerOption& option, JsonValue& value) const
	{
		if (option.Name == "AllowLedgeClimb"_s) {
			const JsonValue& reforgedGameplay = GetMember(entry, "ReforgedGameplay"_s);
			if (!reforgedGameplay.IsNull()) {
				value = reforgedGameplay;
				return;
			}
		}
		value = GetValue(option.Name);
	}
}

#endif
