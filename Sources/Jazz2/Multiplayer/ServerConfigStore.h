#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "ServerInitialization.h"

#include <Containers/Function.h>
#include <Containers/StringView.h>
#include <Core/Json/JsonValue.h>

using namespace Death::Containers;

namespace Jazz2::Multiplayer
{
#ifndef DOXYGEN_GENERATING_OUTPUT
	using Death::Json::JsonValue;
#endif

	/** @brief Result of a change of the configuration file, see @ref ServerConfigStore::Change() */
	enum class ServerConfigResult : std::uint8_t
	{
		Saved,			/**< The file holds the change */
		Unchanged,		/**< There was nothing to change */
		Unreadable,		/**< The file can't be read or isn't valid, it was left as it is */
		NotWritable		/**< The file can't be written, it was left as it is */
	};

	/** @brief One of the files the configuration of a server is read from */
	struct ConfigurationFile
	{
		/** @brief Path as it's written in @cpp "$include" @ce */
		String Path;
		/** @brief What the file holds */
		JsonValue Content;
	};

	/** @brief What the configuration files of a server say, the running configuration can be changed until it's restarted */
	struct SavedConfiguration
	{
		/** @brief All files in the order they're applied, the root one is the last one */
		SmallVector<ConfigurationFile, 0> Files;
		/** @brief Values of all files together, with the default ones for the rest */
		ServerConfiguration Values;
	};

	/**
		@brief Reads the configuration files of a server and writes changes into them

		Only the values that differ are replaced in the text of the file, so comments and formatting written by hand stay. Files
		loaded by @cpp "$include" @ce are never written.
	*/
	class ServerConfigStore
	{
	public:
		ServerConfigStore() = delete;

		/**
		 * @brief Reads the configuration file and all files it includes
		 *
		 * @param path			File to read, relative to the directory of the preferences
		 * @param files			Receives the files in the order they're applied, the root one is the last one
		 * @param isIncomplete	Receives whether an included file couldn't be read
		 *
		 * Returns `false` if the root file can't be read.
		 */
		static bool Load(StringView path, SmallVectorImpl<ConfigurationFile>& files, bool& isIncomplete);
		/**
		 * @brief Changes the configuration file
		 *
		 * @param path		File to change, relative to the directory of the preferences, it's created if there's none
		 * @param change	Changes the values, it's given what is in the file right now
		 *
		 * The previous file is kept as `.bak`.
		 */
		static ServerConfigResult Change(StringView path, Function<void(JsonValue&)>&& change);
	};
}

#endif
