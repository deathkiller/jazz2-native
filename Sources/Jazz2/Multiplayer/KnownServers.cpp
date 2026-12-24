#include "KnownServers.h"

#if defined(WITH_MULTIPLAYER)

#include "NetworkManager.h"
#include "../Utils/JsonFile.h"

#include <Containers/StringConcatenable.h>
#include <IO/FileSystem.h>
#include <Threading/Spinlock.h>

#include <jsoncpp/json.h>

using namespace Death::Containers::Literals;
using namespace Death::IO;
using namespace Death::Threading;

namespace Jazz2::Multiplayer
{
	namespace
	{
		constexpr std::int64_t MaxFileSize = 1024 * 1024;
		// The oldest ones are forgotten, the file isn't meant to be a history
		constexpr std::size_t MaxEndpoints = 200;

		Spinlock _lock;

		String GetFilePath()
		{
			return fs::CombinePath(PreferencesCache::GetDirectory(), "Jazz2.Servers.json"_s);
		}

		bool Load(Json::Value& doc)
		{
			// A file that can't be read is kept as it is, the logins in it would be lost
			return (Utils::JsonFile::Read(GetFilePath(), doc, MaxFileSize, "Known servers"_s) != Utils::JsonFile::ReadResult::Unreadable);
		}

		void Save(const Json::Value& doc)
		{
			if (!Utils::JsonFile::Write(GetFilePath(), doc, false, true)) {
				LOGW("Known servers cannot be saved");
			}
		}

		std::string ToKey(StringView value)
		{
			return std::string(value.data(), value.size());
		}

		std::string ToKey(const Uuid& serverId)
		{
			return ToKey(StringView(NetworkManager::UuidToString(StaticArrayView<Uuid::Size, Uuid::Type>(const_cast<Uuid&>(serverId)))));
		}

		void Remember(Json::Value& doc, const std::string& address, const std::string& serverId)
		{
			const Json::Value& endpoints = static_cast<const Json::Value&>(doc)["Endpoints"];
			std::size_t count = (endpoints.isArray() ? endpoints.size() : 0);

			// The last used one is at the end
			Json::Value updated(Json::arrayValue);
			for (std::size_t i = 0; i < count; i++) {
				const Json::Value& item = endpoints[Json::ArrayIndex(i)];
				std::string_view otherAddress;
				if (i + MaxEndpoints > count && item["Address"].get(otherAddress) == Json::SUCCESS && otherAddress != address) {
					updated.append(item);
				}
			}

			Json::Value current(Json::objectValue);
			current["Address"] = address;
			current["ServerId"] = serverId;
			updated.append(current);
			doc["Endpoints"] = updated;
			Save(doc);
		}
	}

	ServerIdentityState KnownServers::CheckIdentity(StringView endpoint, const Uuid& serverId)
	{
		std::unique_lock<Spinlock> l(_lock);
		Json::Value doc;
		if (!Load(doc)) {
			return ServerIdentityState::New;
		}

		std::string key = ToKey(endpoint);
		std::string id = ToKey(serverId);
		ServerIdentityState state = ServerIdentityState::New;
		for (const Json::Value& item : static_cast<const Json::Value&>(doc)["Endpoints"]) {
			std::string_view address, previousId;
			if (item["Address"].get(address) == Json::SUCCESS && address == key && item["ServerId"].get(previousId) == Json::SUCCESS) {
				state = (previousId == id ? ServerIdentityState::Same : ServerIdentityState::Changed);
			}
		}
		if (state != ServerIdentityState::Changed) {
			Remember(doc, key, id);
		}
		return state;
	}

	void KnownServers::SetIdentity(StringView endpoint, const Uuid& serverId)
	{
		std::unique_lock<Spinlock> l(_lock);
		Json::Value doc;
		if (Load(doc)) {
			Remember(doc, ToKey(endpoint), ToKey(serverId));
		}
	}

	bool KnownServers::TryGetAdminKey(const Uuid& serverId, IdentitySeed& seed)
	{
		std::unique_lock<Spinlock> l(_lock);
		Json::Value doc;
		if (!Load(doc)) {
			return false;
		}

		const Json::Value& admins = doc["Admins"];
		std::string id = ToKey(serverId);
		std::string_view key;
		return (admins.isObject() && admins.isMember(id) && admins[id].isObject() && admins[id]["Key"].get(key) == Json::SUCCESS &&
			IdentityKey::TryParseKey(StringView(key.data(), key.size()), seed));
	}

	void KnownServers::SetAdminKey(const Uuid& serverId, const IdentitySeed& seed)
	{
		std::unique_lock<Spinlock> l(_lock);
		Json::Value doc;
		if (Load(doc)) {
			Json::Value admin(Json::objectValue);
			admin["Key"] = ToKey(StringView(IdentityKey::KeyToString(seed)));
			doc["Admins"][ToKey(serverId)] = admin;
			Save(doc);
		}
	}

	void KnownServers::RemoveAdminKey(const Uuid& serverId)
	{
		std::unique_lock<Spinlock> l(_lock);
		Json::Value doc;
		std::string id = ToKey(serverId);
		if (Load(doc) && doc["Admins"].isObject() && doc["Admins"].isMember(id)) {
			doc["Admins"].removeMember(id);
			Save(doc);
		}
	}

	bool KnownServers::IsAdminRefused(const Uuid& serverId)
	{
		std::unique_lock<Spinlock> l(_lock);
		Json::Value doc;
		if (!Load(doc)) {
			return false;
		}

		const Json::Value& admins = doc["Admins"];
		std::string id = ToKey(serverId);
		bool refused = false;
		return (admins.isObject() && admins.isMember(id) && admins[id].isObject() && admins[id]["LoggedOut"].get(refused) == Json::SUCCESS && refused);
	}

	void KnownServers::SetAdminRefused(const Uuid& serverId, bool refused)
	{
		std::unique_lock<Spinlock> l(_lock);
		Json::Value doc;
		if (!Load(doc)) {
			return;
		}

		std::string id = ToKey(serverId);
		if (refused) {
			Json::Value admin(Json::objectValue);
			admin["LoggedOut"] = true;
			doc["Admins"][id] = admin;
		} else if (doc["Admins"].isObject() && doc["Admins"].isMember(id)) {
			doc["Admins"][id].removeMember("LoggedOut");
		} else {
			return;
		}
		Save(doc);
	}
}

#endif
