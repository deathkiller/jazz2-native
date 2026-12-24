#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "IdentityKey.h"
#include "../PreferencesCache.h"

namespace Jazz2::Multiplayer
{
	/** @brief What is known about the identity of a server, see @ref KnownServers::CheckIdentity() */
	enum class ServerIdentityState : std::uint8_t
	{
		New,		/**< Nothing was known about the server at the address yet */
		Same,		/**< It's the server that was at the address before */
		Changed		/**< Another server was at the address before */
	};

	/**
		@brief Servers this client connected to before

		Remembers which server was at an address typed by the player, because nobody else can tell whether it's still the same
		one, and the logins of admins. The file is in the directory of the preferences, see @ref PreferencesCache::GetDirectory().
	*/
	class KnownServers
	{
	public:
		KnownServers() = delete;

		/** @brief Compares the server at an address with the one remembered, it's remembered from now on unless another one was there */
		static ServerIdentityState CheckIdentity(StringView endpoint, const Uuid& serverId);
		/** @brief Remembers the server at an address, once the player confirmed that another one is there now */
		static void SetIdentity(StringView endpoint, const Uuid& serverId);

		/** @brief Gets the key of an admin group saved for a server, returns `false` if there's none */
		static bool TryGetAdminKey(const Uuid& serverId, IdentitySeed& seed);
		/** @brief Saves the key of an admin group for a server, the player wants to be an admin there from now on */
		static void SetAdminKey(const Uuid& serverId, const IdentitySeed& seed);
		/** @brief Deletes the key of an admin group saved for a server, because it's no longer valid */
		static void RemoveAdminKey(const Uuid& serverId);
		/** @brief Returns `true` if the player logged out as an admin of a server, so it shouldn't become one by its ID */
		static bool IsAdminRefused(const Uuid& serverId);
		/** @brief Sets whether the player wants the rights of an admin its ID gives it, a saved key is deleted if not */
		static void SetAdminRefused(const Uuid& serverId, bool refused);
	};
}

#endif
