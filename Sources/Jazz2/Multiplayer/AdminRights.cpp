#include "AdminRights.h"

#if defined(WITH_MULTIPLAYER)

#include <Containers/StaticArray.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>

using namespace Death::Containers::Literals;

namespace Jazz2::Multiplayer
{
	namespace
	{
		struct NamedRight
		{
			StringView Name;
			AdminRights Value;
		};

		// Managing admins has no name, it would allow to get all the other rights anyway
		constexpr NamedRight NamedRights[] = {
			{ "spectate"_s, AdminRights::Spectate },
			{ "view-players"_s, AdminRights::ViewPlayers },
			{ "players"_s, AdminRights::Players },
			{ "bans"_s, AdminRights::Bans },
			{ "rounds"_s, AdminRights::Rounds },
			{ "view-config"_s, AdminRights::ViewConfig },
			{ "config"_s, AdminRights::Config },
			{ "packs"_s, AdminRights::Packs }
		};

		AdminRights FindRight(StringView name)
		{
			String lowercaseName = StringUtils::lowercase(name);
			if (lowercaseName == "*"_s) {
				return AdminRights::All;
			}
			for (const NamedRight& right : NamedRights) {
				if (lowercaseName == right.Name) {
					return right.Value;
				}
			}
			return AdminRights::None;
		}
	}

	AdminGroup::AdminGroup()
		: Rights(AdminRights::None), HasKey(false), Key{}
	{
	}

	bool HasAdminRights(AdminRights rights, AdminRights required)
	{
		// Whoever can change something can also see it
		if ((rights & AdminRights::Players) == AdminRights::Players) {
			rights |= AdminRights::Spectate | AdminRights::ViewPlayers;
		}
		if ((rights & AdminRights::Config) == AdminRights::Config) {
			rights |= AdminRights::ViewConfig;
		}
		return ((rights & required) == required);
	}

	bool IsAdminRightName(StringView value)
	{
		return (FindRight(value.trimmed()) != AdminRights::None);
	}

	bool TryParseAdminRights(StringView value, AdminRights& rights)
	{
		rights = AdminRights::None;
		bool success = true;
		while (!value.empty()) {
			auto parts = value.partition(',');
			StringView name = parts[0].trimmed();
			if (!name.empty()) {
				AdminRights right = FindRight(name);
				if (right == AdminRights::None) {
					success = false;
				}
				rights |= right;
			}
			value = parts[2];
		}
		return success;
	}

	String AdminRightsToString(AdminRights rights)
	{
		if (rights == AdminRights::All) {
			return "*"_s;
		}

		String result;
		for (const NamedRight& right : NamedRights) {
			if ((rights & right.Value) == right.Value) {
				result = (result.empty() ? String(right.Name) : String(result + ", "_s + right.Name));
			}
		}
		return result;
	}
}

#endif
