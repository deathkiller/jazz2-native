#include "KnownServers.h"

#if defined(WITH_MULTIPLAYER)

#include "NetworkManager.h"
#include "../Utils/JsonFile.h"

#include <Containers/StringConcatenable.h>
#include <Core/Json/JsonDocument.h>
#include <Core/Json/JsonValue.h>
#include <IO/FileSystem.h>
#include <Threading/Spinlock.h>

using namespace Death::Containers::Literals;
using namespace Death::IO;
using namespace Death::Json;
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

		template<class T> bool Load(T& doc)
		{
			// A file that can't be read is kept as it is, the logins in it would be lost
			return (Utils::JsonFile::Read(GetFilePath(), doc, MaxFileSize, "Known servers"_s) != Utils::JsonFile::ReadResult::Unreadable);
		}

		void Save(const JsonValue& doc)
		{
			if (!Utils::JsonFile::Write(GetFilePath(), doc, false, true)) {
				LOGW("Known servers cannot be saved");
			}
		}

		String ToKey(const Uuid& serverId)
		{
			return NetworkManager::UuidToString(StaticArrayView<Uuid::Size, Uuid::Type>(const_cast<Uuid&>(serverId)));
		}

		void Remember(JsonValue& doc, StringView address, StringView serverId)
		{
			const JsonValue& endpoints = doc["Endpoints"_s];
			std::size_t count = (endpoints.IsArray() ? endpoints.Size() : 0);

			// The last used one is at the end
			JsonValue updated = JsonValue::MakeArray();
			for (std::size_t i = 0; i < count; i++) {
				const JsonValue& item = endpoints[i];
				StringView otherAddress;
				if (i + MaxEndpoints > count && item.TryGet("Address"_s, otherAddress) && otherAddress != address) {
					updated.Append(item);
				}
			}

			JsonValue current = JsonValue::MakeObject();
			current.Set("Address"_s, address);
			current.Set("ServerId"_s, serverId);
			updated.Append(Death::move(current));
			doc.Set("Endpoints"_s, Death::move(updated));
			Save(doc);
		}
	}

	ServerIdentityState KnownServers::CheckIdentity(StringView endpoint, const Uuid& serverId)
	{
		std::unique_lock<Spinlock> l(_lock);
		JsonValue doc;
		if (!Load(doc)) {
			return ServerIdentityState::New;
		}

		String id = ToKey(serverId);
		ServerIdentityState state = ServerIdentityState::New;
		for (const JsonValue& item : doc["Endpoints"_s].GetElements()) {
			StringView address, previousId;
			if (item.TryGet("Address"_s, address) && address == endpoint && item.TryGet("ServerId"_s, previousId)) {
				state = (previousId == id ? ServerIdentityState::Same : ServerIdentityState::Changed);
			}
		}
		if (state != ServerIdentityState::Changed) {
			Remember(doc, endpoint, id);
		}
		return state;
	}

	void KnownServers::SetIdentity(StringView endpoint, const Uuid& serverId)
	{
		std::unique_lock<Spinlock> l(_lock);
		JsonValue doc;
		if (Load(doc)) {
			Remember(doc, endpoint, ToKey(serverId));
		}
	}

	bool KnownServers::TryGetAdminKey(const Uuid& serverId, IdentitySeed& seed)
	{
		std::unique_lock<Spinlock> l(_lock);
		JsonDocument doc;
		StringView key;
		return (Load(doc) && doc["Admins"_s][ToKey(serverId)].TryGet("Key"_s, key) && IdentityKey::TryParseKey(key, seed));
	}

	void KnownServers::SetAdminKey(const Uuid& serverId, const IdentitySeed& seed)
	{
		std::unique_lock<Spinlock> l(_lock);
		JsonValue doc;
		if (Load(doc)) {
			JsonValue admin = JsonValue::MakeObject();
			admin.Set("Key"_s, IdentityKey::KeyToString(seed));
			doc.GetOrAdd("Admins"_s).Set(ToKey(serverId), Death::move(admin));
			Save(doc);
		}
	}

	void KnownServers::RemoveAdminKey(const Uuid& serverId)
	{
		std::unique_lock<Spinlock> l(_lock);
		JsonValue doc;
		if (!Load(doc)) {
			return;
		}
		JsonValue* admins = doc.Find("Admins"_s);
		if (admins != nullptr && admins->Remove(ToKey(serverId))) {
			Save(doc);
		}
	}

	bool KnownServers::IsAdminRefused(const Uuid& serverId)
	{
		std::unique_lock<Spinlock> l(_lock);
		JsonDocument doc;
		return (Load(doc) && doc["Admins"_s][ToKey(serverId)].GetBool("LoggedOut"_s));
	}

	void KnownServers::SetAdminRefused(const Uuid& serverId, bool refused)
	{
		std::unique_lock<Spinlock> l(_lock);
		JsonValue doc;
		if (!Load(doc)) {
			return;
		}

		String id = ToKey(serverId);
		if (refused) {
			JsonValue admin = JsonValue::MakeObject();
			admin.Set("LoggedOut"_s, true);
			doc.GetOrAdd("Admins"_s).Set(id, Death::move(admin));
		} else {
			JsonValue* admins = doc.Find("Admins"_s);
			JsonValue* admin = (admins != nullptr ? admins->Find(id) : nullptr);
			if (admin == nullptr) {
				return;
			}
			admin->Remove("LoggedOut"_s);
		}
		Save(doc);
	}
}

#endif
