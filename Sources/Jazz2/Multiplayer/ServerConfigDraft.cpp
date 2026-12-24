#include "ServerConfigDraft.h"

#if defined(WITH_MULTIPLAYER)

#include "Announcement.h"
#include "../Utils/JsonFile.h"

#include <Base/Format.h>
#include <Containers/StringStlView.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::Multiplayer
{
	namespace
	{
		std::string ToKey(StringView value)
		{
			return std::string(value.data(), value.size());
		}

		String ToCompactText(const Json::Value& value)
		{
			// Also with null members, so an item of a list is still the same once it's sent back
			std::string text = Utils::JsonFile::ToString(value, true, true);
			return String(text.data(), text.size());
		}

		bool HasName(const Json::Value& list, StringView name)
		{
			for (const Json::Value& item : list) {
				std::string_view text;
				if (item.get(text) == Json::SUCCESS && StringView(text) == name) {
					return true;
				}
			}
			return false;
		}

		bool IsList(StringView name)
		{
			return (name == ServerConfigDraft::Playlist || name == ServerConfigDraft::Announcements);
		}

		bool HasItem(ArrayView<const ConfigurationFile> files, StringView name, const Json::Value& item)
		{
			for (const ConfigurationFile& file : files) {
				for (const Json::Value& other : file.Content[std::string_view(name)]) {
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

	bool ServerConfigChange::IsValueValid(StringView name, const Json::Value& value)
	{
		if (IsList(name)) {
			if (!IsListEditable(name, value)) {
				return false;
			}
			for (const Json::Value& item : value) {
				if (!IsItemValid(name, item)) {
					return false;
				}
			}
			return true;
		}
		const ServerOption* option = ServerOption::Find(name);
		std::string_view text;
		if (option == nullptr || (value.get(text) == Json::SUCCESS && text.size() > MaxTextLength)) {
			return false;
		}
		ServerConfiguration target{};
		return option->Read(value, target);
	}

	bool ServerConfigChange::IsListEditable(StringView name, const Json::Value& value)
	{
		return (IsList(name) && value.isArray() && value.size() <= (name == ServerConfigDraft::Playlist ? MaxPlaylistSize : MaxAnnouncements));
	}

	bool ServerConfigChange::IsItemValid(StringView name, const Json::Value& item)
	{
		if (name == ServerConfigDraft::Announcements) {
			Announcement announcement;
			String error;
			return Announcement::TryRead(item, announcement, error);
		}

		std::string_view levelName;
		if (!item.isObject() || item["LevelName"].get(levelName) != Json::SUCCESS || levelName.empty() || levelName.size() > 256) {
			return false;
		}
		for (auto it = item.begin(); it != item.end(); ++it) {
			if (it->isNull()) {
				// The same as if it wasn't there
				continue;
			}
			// Anything else written there by hand stays, but it can't be another list
			const ServerOption* option = ServerOption::Find(std::string_view(it.name()));
			PlaylistEntry target{};
			if (option != nullptr && option->IsRound() ? !option->Read(*it, target) : (it->isObject() || it->isArray())) {
				return false;
			}
		}
		return true;
	}

	String ServerConfigChange::GetRevision(StringView name, const Json::Value& value)
	{
		// The server uses a list also if some of its items aren't valid, but no other value that isn't
		if (IsList(name) ? !value.isArray() : (value.isNull() || !IsValueValid(name, value))) {
			return {};
		}
		String text = ToCompactText(value);
		// FNV-1a, it only has to tell apart what two admins wrote
		std::uint64_t hash = 0xcbf29ce484222325ull;
		for (char c : text) {
			hash = (hash ^ std::uint8_t(c)) * 0x100000001b3ull;
		}
		return format("{:x}-{}", hash, std::uint32_t(text.size()));
	}

	String ServerConfigChange::ToText(ArrayView<const ServerConfigChange> changes)
	{
		Json::Value list(Json::arrayValue);
		for (const ServerConfigChange& change : changes) {
			Json::Value item(Json::objectValue);
			item["Name"] = ToKey(change.Name);
			if (!change.BaseRevision.empty()) {
				item["Base"] = ToKey(change.BaseRevision);
			}
			if (!change.Value.isNull()) {
				item["Value"] = change.Value;
			}
			list.append(Death::move(item));
		}
		return ToCompactText(list);
	}

	bool ServerConfigChange::TryFromText(StringView text, SmallVectorImpl<ServerConfigChange>& changes, ArrayView<const ConfigurationFile> files)
	{
		changes.clear();
		Json::Value list;
		if (!Utils::JsonFile::Parse(text, list) || !list.isArray()) {
			return false;
		}
		for (const Json::Value& item : list) {
			std::string_view name, base;
			if (!item.isObject() || item["Name"].get(name) != Json::SUCCESS || !IsNameValid(name)) {
				return false;
			}
			for (const ServerConfigChange& change : changes) {
				if (change.Name == StringView(name)) {
					return false;
				}
			}
			const Json::Value& value = item["Value"];
			if (!value.isNull() && !IsValueValid(name, value)) {
				if (files.empty() || !IsListEditable(name, value)) {
					return false;
				}
				for (const Json::Value& listItem : value) {
					if (!IsItemValid(name, listItem) && !HasItem(files, name, listItem)) {
						return false;
					}
				}
			}
			item["Base"].get(base);
			changes.push_back(ServerConfigChange{ String(StringView(name)), value, String(StringView(base)) });
		}
		return true;
	}

	ServerConfigDraft::ServerConfigDraft()
		: _revision(0), _version(0), _saved(Json::objectValue), _root(Json::objectValue), _included(Json::objectValue), _defaults(Json::objectValue),
			_origins(Json::objectValue), _secrets(Json::arrayValue), _rootSecrets(Json::arrayValue), _tooLong(Json::arrayValue),
			_countedVersion(0), _changeCount(0)
	{
	}

	const Json::Value& ServerConfigDraft::GetMember(const Json::Value& value, StringView name)
	{
		return value[std::string_view(name)];
	}

	String ServerConfigDraft::Describe(ArrayView<const ConfigurationFile> files, bool reforgedGameplay)
	{
		Json::Value root(Json::objectValue), included(Json::objectValue), origins(Json::objectValue), defaults(Json::objectValue);
		Json::Value secrets(Json::arrayValue), rootSecrets(Json::arrayValue), paths(Json::arrayValue), tooLong(Json::arrayValue);

		for (std::size_t i = 0; i < files.size(); i++) {
			const ConfigurationFile& file = files[i];
			bool isRoot = (i + 1 == files.size());
			if (!isRoot) {
				paths.append(ToKey(file.Path));
			}

			auto addValue = [&](StringView name) {
				const Json::Value& value = GetMember(file.Content, name);
				if (value.isNull() || !ServerConfigChange::IsValueValid(name, value)) {
					return;
				}
				(isRoot ? root : included)[ToKey(name)] = value;
				if (!isRoot) {
					origins[ToKey(name)] = ToKey(file.Path);
				}
			};
			for (const ServerOption& option : ServerOption::GetAll()) {
				if (option.HasFlag(ServerOptionFlags::Secret)) {
					ServerConfiguration target{};
					std::string_view text;
					if (GetMember(file.Content, option.Name).get(text) == Json::SUCCESS) {
						if (!text.empty() && !HasName(secrets, option.Name)) {
							secrets.append(ToKey(option.Name));
						}
						if (isRoot) {
							rootSecrets.append(ToKey(option.Name));
							if (text.empty()) {
								// Removes what an included file sets
								Json::Value others(Json::arrayValue);
								for (const Json::Value& item : secrets) {
									if (item.asString() != ToKey(option.Name)) {
										others.append(item);
									}
								}
								secrets = others;
							}
						} else {
							origins[ToKey(option.Name)] = ToKey(file.Path);
						}
					}
					continue;
				}
				addValue(option.Name);
				if (!isRoot && option.Name == "ReforgedGameplay"_s && file.Content.isMember("ReforgedGameplay")) {
					// It follows the last one of them
					included.removeMember("AllowLedgeClimb");
				}
			}
			for (StringView name : { Playlist, Announcements }) {
				const Json::Value& value = GetMember(file.Content, name);
				if (!value.isArray()) {
					continue;
				}
				// It replaces the one of the previous file, whether it can be edited or not
				Json::Value others(Json::arrayValue);
				for (const Json::Value& item : tooLong) {
					if (item.asString() != ToKey(name)) {
						others.append(item);
					}
				}
				tooLong = others;
				if (ServerConfigChange::IsListEditable(name, value)) {
					(isRoot ? root : included)[ToKey(name)] = value;
				} else {
					tooLong.append(ToKey(name));
					included.removeMember(ToKey(name));
				}
				if (!isRoot) {
					origins[ToKey(name)] = ToKey(file.Path);
				}
			}
		}

		ServerConfiguration defaultConfig{};
		ServerOption::SetDefaults(defaultConfig, reforgedGameplay);
		for (const ServerOption& option : ServerOption::GetAll()) {
			Json::Value value;
			option.Write(defaultConfig, value);
			if (!value.isNull() && !option.HasFlag(ServerOptionFlags::Secret)) {
				defaults[ToKey(option.Name)] = value;
			}
		}

		Json::Value doc(Json::objectValue);
		doc["Root"] = root;
		doc["Included"] = included;
		doc["Origins"] = origins;
		doc["Defaults"] = defaults;
		doc["Secrets"] = secrets;
		doc["RootSecrets"] = rootSecrets;
		doc["TooLong"] = tooLong;
		doc["Files"] = paths;
		return ToCompactText(doc);
	}

	bool ServerConfigDraft::Load(StringView text, std::uint64_t revision)
	{
		Json::Value doc;
		if (!Utils::JsonFile::Parse(text, doc) || !doc.isObject()) {
			return false;
		}
		for (const char* name : { "Root", "Included", "Origins", "Defaults" }) {
			if (!doc[name].isObject()) {
				return false;
			}
		}
		// The server can be anybody's, pages get only values the options can really have
		for (const char* name : { "Root", "Included", "Defaults" }) {
			Json::Value values(Json::objectValue);
			const Json::Value& source = doc[name];
			for (auto it = source.begin(); it != source.end(); ++it) {
				std::string_view key = it.name();
				const ServerOption* option = ServerOption::Find(key);
				// Lists can hold anything, what isn't valid in them is only shown
				if (option != nullptr ? !option->HasFlag(ServerOptionFlags::Secret) && ServerConfigChange::IsValueValid(key, *it) : ServerConfigChange::IsListEditable(key, *it)) {
					values[std::string(key)] = *it;
				}
			}
			doc[name] = values;
		}
		for (const char* name : { "Secrets", "RootSecrets", "TooLong", "Files" }) {
			if (!doc[name].isArray()) {
				doc[name] = Json::Value(Json::arrayValue);
			}
		}

		// What was changed here stays, everything else is taken over
		SmallVector<ServerConfigChange, 0> changes;
		GetChanges(changes);
		SmallVector<String, 0> conflicts;
		for (const ServerConfigChange& change : changes) {
			const ServerOption* option = ServerOption::Find(change.Name);
			bool isSecret = (option != nullptr && option->HasFlag(ServerOptionFlags::Secret));
			const Json::Value& value = GetMember(doc["Root"], change.Name);
			if (!isSecret && ServerConfigChange::GetRevision(change.Name, value) != change.BaseRevision && value != change.Value) {
				conflicts.push_back(change.Name);
			}
		}
		for (const String& name : _conflicts) {
			// It can't be told apart anymore, but it still wasn't solved
			if (IsChanged(name) && GetMember(doc["Root"], name) != GetMember(_root, name)) {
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
		_saved = doc["Root"];
		_root = _saved;
		_included = doc["Included"];
		_defaults = doc["Defaults"];
		_origins = doc["Origins"];
		_secrets = doc["Secrets"];
		_rootSecrets = doc["RootSecrets"];
		_tooLong = doc["TooLong"];
		_files.clear();
		for (const Json::Value& path : doc["Files"]) {
			std::string_view value;
			if (path.get(value) == Json::SUCCESS) {
				_files.push_back(String(StringView(value)));
			}
		}
		_conflicts = Death::move(conflicts);
		for (const ServerConfigChange& change : changes) {
			if (change.Value.isNull()) {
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
				return (_root.isMember(std::string_view(name)) ? !GetMember(_root, name).isNull() : HasName(_rootSecrets, name));
			}
		}
		return _root.isMember(std::string_view(name));
	}

	const Json::Value& ServerConfigDraft::GetValue(StringView name) const
	{
		const Json::Value& value = GetMember(_root, name);
		return (!value.isNull() ? value : GetInheritedValue(name));
	}

	const Json::Value& ServerConfigDraft::GetInheritedValue(StringView name) const
	{
		if (name == "AllowLedgeClimb"_s) {
			// It follows the reforged gameplay unless it's set in the same or a later file
			const Json::Value& reforgedGameplay = GetMember(_root, "ReforgedGameplay"_s);
			if (!reforgedGameplay.isNull()) {
				return reforgedGameplay;
			}
			const Json::Value& included = GetMember(_included, name);
			return (!included.isNull() ? included : GetInheritedValue("ReforgedGameplay"_s));
		}
		const Json::Value& included = GetMember(_included, name);
		return (!included.isNull() ? included : GetMember(_defaults, name));
	}

	StringView ServerConfigDraft::GetOrigin(StringView name) const
	{
		if (name == "AllowLedgeClimb"_s && _root.isMember("ReforgedGameplay")) {
			return {};
		}
		std::string_view path;
		return (GetMember(_origins, name).get(path) == Json::SUCCESS ? StringView(path) : StringView());
	}

	bool ServerConfigDraft::IsSecretSet(StringView name) const
	{
		if (_root.isMember(std::string_view(name))) {
			std::string_view text;
			if (GetMember(_root, name).get(text) == Json::SUCCESS) {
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

	void ServerConfigDraft::SetValue(StringView name, const Json::Value& value)
	{
		_root[ToKey(name)] = value;
		_version++;
	}

	void ServerConfigDraft::ResetValue(StringView name)
	{
		_version++;
		const ServerOption* option = ServerOption::Find(name);
		if (option != nullptr && option->HasFlag(ServerOptionFlags::Secret) && HasName(_rootSecrets, name)) {
			// It isn't known here what is removed, only that it is
			_root[ToKey(name)] = Json::Value();
		} else {
			_root.removeMember(ToKey(name));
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
			std::string key = ToKey(change.Name);
			// A removed secret one stays there as null
			if (change.Value.isNull() && !(_root.isMember(key) && GetMember(_root, change.Name).isNull())) {
				_saved.removeMember(key);
			} else {
				_saved[key] = change.Value;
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
		std::string_view key = name;
		return (_root.isMember(key) != _saved.isMember(key) || GetMember(_root, name) != GetMember(_saved, name));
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

	void ServerConfigDraft::GetEntryValue(const Json::Value& entry, const ServerOption& option, Json::Value& value) const
	{
		const Json::Value& own = GetMember(entry, option.Name);
		if (!own.isNull()) {
			value = own;
		} else {
			GetEntryInheritedValue(entry, option, value);
		}
	}

	void ServerConfigDraft::GetEntryInheritedValue(const Json::Value& entry, const ServerOption& option, Json::Value& value) const
	{
		if (option.Name == "AllowLedgeClimb"_s) {
			const Json::Value& reforgedGameplay = GetMember(entry, "ReforgedGameplay"_s);
			if (!reforgedGameplay.isNull()) {
				value = reforgedGameplay;
				return;
			}
		}
		value = GetValue(option.Name);
	}
}

#endif
