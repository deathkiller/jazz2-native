#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "ServerConfigStore.h"
#include "ServerOptions.h"

namespace Jazz2::Multiplayer
{
	/**
		@brief Change of a single value in the configuration file of a server

		A value is anything described by @ref ServerOption, the whole playlist, or the whole list of announcements. Nothing else
		can be changed this way, access lists and admins have actions of their own.
	*/
	struct ServerConfigChange
	{
		/** @brief Most entries of a playlist */
		static constexpr std::uint32_t MaxPlaylistSize = 2000;
		/** @brief Most announcements */
		static constexpr std::uint32_t MaxAnnouncements = 100;
		/** @brief Longest text of an option in bytes */
		static constexpr std::size_t MaxTextLength = 4000;

		/** @brief Name of the value */
		String Name;
		/** @brief New value, null removes it from the file, so it's inherited */
		Json::Value Value;
		/** @brief What was in the file when the admin changed it, see @ref GetRevision() */
		String BaseRevision;

		/** @brief Returns `true` if the value can be changed this way */
		static bool IsNameValid(StringView name);
		/** @brief Returns `true` if the file can hold the value, null can't be there */
		static bool IsValueValid(StringView name, const Json::Value& value);
		/** @brief Returns `true` if it's the playlist or the announcements and it isn't too long, its items don't have to be valid */
		static bool IsListEditable(StringView name, const Json::Value& value);
		/** @brief Returns `true` if everything in the item of a list is valid, the server ignores what isn't */
		static bool IsItemValid(StringView name, const Json::Value& item);
		/** @brief Returns a short text that differs for every value, empty for one the server doesn't use at all */
		static String GetRevision(StringView name, const Json::Value& value);

		/** @brief Writes changes into a text */
		static String ToText(ArrayView<const ServerConfigChange> changes);
		/**
		 * @brief Reads changes from a text, returns `false` if any of them isn't valid
		 *
		 * An item of a list that isn't valid is accepted only if it's already in any of @p files, so it isn't lost.
		 */
		static bool TryFromText(StringView text, SmallVectorImpl<ServerConfigChange>& changes, ArrayView<const ConfigurationFile> files = {});
	};

	/**
		@brief Configuration of a server edited by an admin

		Holds what the configuration files say and what the admin changed in it, until it's applied or discarded. Only the root file
		can be changed, everything else is inherited from included files or it's a default value. What another admin changes
		meanwhile is taken over, unless it's changed here too.
	*/
	class ServerConfigDraft
	{
	public:
		/** @brief Name of the playlist, see @ref ServerConfigChange */
		static constexpr StringView Playlist = StringView("Playlist", 8, StringViewFlags::Global | StringViewFlags::NullTerminated);
		/** @brief Name of the announcements, see @ref ServerConfigChange */
		static constexpr StringView Announcements = StringView("Announcements", 13, StringViewFlags::Global | StringViewFlags::NullTerminated);

		/** @brief Creates an empty draft */
		ServerConfigDraft();

		/** @brief Describes the files for admins, secret options aren't there, only that they're set */
		static String Describe(ArrayView<const ConfigurationFile> files, bool reforgedGameplay);

		/** @brief Uses another version of the files, changes made here stay, returns `false` if it can't be read */
		bool Load(StringView text, std::uint64_t revision);
		/** @brief Returns the version of the files, zero if nothing was loaded yet */
		std::uint64_t GetRevision() const {
			return _revision;
		}

		/** @brief Returns a number that changes with every change here and with every loaded version */
		std::uint32_t GetVersion() const {
			return _version;
		}

		/** @brief Returns `false` if the playlist or the announcements are too long to be edited, they aren't known here then */
		bool IsEditable(StringView name) const;
		/** @brief Returns `true` if the root file has a value of its own */
		bool IsOwn(StringView name) const;
		/** @brief Returns the value that is used, for an option that isn't set by anything it can be null, as it is for secret ones */
		const Json::Value& GetValue(StringView name) const;
		/** @brief Returns the value that would be used if the root file had none of its own */
		const Json::Value& GetInheritedValue(StringView name) const;
		/** @brief Returns the included file the inherited value comes from, empty if it's a default one */
		StringView GetOrigin(StringView name) const;
		/** @brief Returns `true` if a secret option is set, the value itself isn't known */
		bool IsSecretSet(StringView name) const;
		/** @brief Returns included files */
		ArrayView<const String> GetIncludedFiles() const;

		/** @brief Sets the value in the root file */
		void SetValue(StringView name, const Json::Value& value);
		/** @brief Removes the value from the root file */
		void ResetValue(StringView name);
		/** @brief Returns to what is in the files */
		void Discard();
		/** @brief Called after the changes were written into the file, what was changed again meanwhile is still a change */
		void AcceptChanges(ArrayView<const ServerConfigChange> changes);

		/** @brief Returns `true` if anything was changed */
		bool HasChanges() const {
			return (GetChangeCount() != 0);
		}
		/** @brief Returns how many values were changed */
		std::uint32_t GetChangeCount() const;
		/** @brief Returns `true` if the value was changed */
		bool IsChanged(StringView name) const;
		/** @brief Returns `true` if the value was changed here and by somebody else too, applying it would replace the other change */
		bool HasConflict(StringView name) const;
		/** @brief Returns everything that was changed */
		void GetChanges(SmallVectorImpl<ServerConfigChange>& changes) const;

		/** @brief Returns the value of an option of a playlist entry, its own or inherited one, null if the game mode decides */
		void GetEntryValue(const Json::Value& entry, const ServerOption& option, Json::Value& value) const;
		/** @brief Returns the value an entry would have if it had none of its own */
		void GetEntryInheritedValue(const Json::Value& entry, const ServerOption& option, Json::Value& value) const;

	private:
		std::uint64_t _revision;
		std::uint32_t _version;
		Json::Value _saved;			// Values of the root file
		Json::Value _root;			// The same ones with changes
		Json::Value _included;
		Json::Value _defaults;
		Json::Value _origins;
		Json::Value _secrets;
		Json::Value _rootSecrets;
		Json::Value _tooLong;		// Lists that can't be edited, see IsEditable()
		SmallVector<String, 0> _files;
		SmallVector<String, 0> _conflicts;
		// Comparing the whole playlist takes a while and it's asked in every frame
		mutable std::uint32_t _countedVersion;
		mutable std::uint32_t _changeCount;

		void GetRoundOptions(RoundOptions& round) const;
		static const Json::Value& GetMember(const Json::Value& value, StringView name);
	};
}

#endif
