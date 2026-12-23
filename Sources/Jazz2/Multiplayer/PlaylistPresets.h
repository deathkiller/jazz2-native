#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "AdminProtocol.h"

#include <jsoncpp/forwards.h>

namespace Jazz2::Multiplayer
{
	/**
		@brief Playlists saved for later

		Each is a file in the `Playlists` directory next to the preferences. It's an ordinary configuration file with nothing but
		a playlist in it, so a configuration can also include it by @cpp "$include" @ce.
	*/
	class PlaylistPresets
	{
	public:
		/** @brief Longest name in bytes */
		static constexpr std::size_t MaxNameLength = 64;
		/** @brief Most saved playlists, another one can't be saved then */
		static constexpr std::size_t MaxCount = 100;

		PlaylistPresets() = delete;

		/** @brief Returns `true` if every file system takes the name */
		static bool IsValidName(StringView name);
		/** @brief Returns the path of the file, relative to the directory of the preferences */
		static String GetPath(StringView name);
		/** @brief Returns all saved playlists sorted by name, without telling which are included */
		static void GetAll(SmallVectorImpl<AdminPreset>& presets);

		/** @brief Reads a playlist, @p content has only `Playlist` and `RandomizePlaylist` then */
		static AdminActionResult Load(StringView name, Json::Value& content);
		/** @brief Saves a playlist, @p content is the same as in @ref Load() */
		static AdminActionResult Save(StringView name, const Json::Value& content, bool replaces);
		/** @brief Changes the name */
		static AdminActionResult Rename(StringView name, StringView newName);
		/** @brief Removes a playlist */
		static AdminActionResult Remove(StringView name);

	private:
		static String GetFullPath(StringView name);
	};
}

#endif
