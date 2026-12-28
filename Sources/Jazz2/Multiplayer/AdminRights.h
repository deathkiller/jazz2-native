#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "IdentityKey.h"

#include <Containers/String.h>
#include <Containers/StringView.h>

using namespace Death::Containers;

namespace Jazz2::Multiplayer
{
	/**
		@brief What an admin of a server is allowed to do

		Written in the configuration as names separated by commas, or @cpp "*" @ce for everything.
		Supports a bitwise combination of its member values.
	*/
	enum class AdminRights : std::uint32_t
	{
		None = 0,				/**< Not an admin */

		Players = 0x01,			/**< `players` --- message, announce, mute, kick, kill, change team and focus spectators */
		Bans = 0x02,			/**< `bans` --- ban, unban, change the whitelist and see addresses of players */
		Rounds = 0x04,			/**< `rounds` --- change the level, the game mode and the rules of the running round, jump in the playlist */
		Config = 0x08,			/**< `config` --- change the playlist, its presets, options and announcements in the configuration file */
		Packs = 0x10,			/**< `packs` --- install, upload and remove level packs, which can contain scripts */
		Admins = 0x20,			/**< Manage admins and their groups, only together with all other rights */
		Spectate = 0x40,		/**< `spectate` --- look around freely and zoom the view while spectating, included in @ref Players */
		ViewPlayers = 0x80,		/**< `view-players` --- see the list of players, but do nothing with them, included in @ref Players */
		ViewConfig = 0x100,		/**< `view-config` --- see the configuration, but not change it, included in @ref Config */

		/** @brief Rights that don't allow to change anything, a player with only these isn't treated as an admin in the game */
		ReadOnly = Spectate | ViewPlayers | ViewConfig,
		/** @brief `*` --- everything */
		All = Players | Bans | Rounds | Config | Packs | Admins | ReadOnly
	};

	DEATH_ENUM_FLAGS(AdminRights);

	/**
		@brief Group of admins of a server

		A player belongs to the group if it knows its password, or if its ID is listed with the name of the group.
	*/
	struct AdminGroup
	{
		/** @brief Name */
		String Name;
		/** @brief What the admins of the group are allowed to do */
		AdminRights Rights;
		/** @brief Whether the group has a password, otherwise it's only for the listed IDs */
		bool HasKey;
		/** @brief Public key derived from the password, see @ref IdentityKey::CreateSeedFromPassword() */
		IdentityPublicKey Key;
		/** @brief Password written into the configuration by hand, empty if there's only the key */
		String Password;

		/** @brief Creates a group without rights */
		AdminGroup();
	};

	/** @brief Returns `true` if all of the required rights are among the given ones, or included in them */
	bool HasAdminRights(AdminRights rights, AdminRights required);
	/** @brief Returns `true` if the text is a name of a right, so a group can't be named like that */
	bool IsAdminRightName(StringView value);
	/**
	 * @brief Parses a list of rights
	 *
	 * Returns `false` if any of the names isn't known, @p rights are then those that are.
	 */
	bool TryParseAdminRights(StringView value, AdminRights& rights);
	/** @brief Converts rights to the string representation used in the configuration */
	String AdminRightsToString(AdminRights rights);
}

#endif
