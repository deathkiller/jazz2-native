#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "ServerInitialization.h"

#include <Containers/ArrayView.h>
#include <Core/Json/Json.h>

namespace Jazz2::Multiplayer
{
#ifndef DOXYGEN_GENERATING_OUTPUT
	using Death::Json::JsonValue;
#endif

	/** @brief Type of the value of a @ref ServerOption */
	enum class ServerOptionType : std::uint8_t
	{
		Bool,				/**< Yes or no */
		OptionalBool,		/**< Yes or no, the game mode decides if it isn't set */
		Integer,			/**< Number, see @ref ServerOption::Min and @ref ServerOption::Max */
		Text,				/**< Text */
		Addresses,			/**< List of addresses, or only one of them as a text */
		GameMode,			/**< Name of a game mode */
		PlayerTypes,		/**< Bits of the characters that can be chosen */
		Events,				/**< List of events that are posted to a webhook */
		Mutators			/**< List of mutators, an entry of the playlist adds its own ones to the inherited ones */
	};

	/** @brief Flags of a @ref ServerOption */
	enum class ServerOptionFlags : std::uint8_t
	{
		None = 0,

		Round = 0x01,		/**< Belongs to @ref RoundOptions, so an entry of the playlist can have its own */
		Live = 0x02,		/**< Can be changed in a running round, only with @ref ServerOptionFlags::Round */
		Restart = 0x04,		/**< Used only when the server starts */
		Secret = 0x08		/**< Never sent to anybody, only that it's set */
	};

	DEATH_ENUM_FLAGS(ServerOptionFlags);

	/**
		@brief Option of a server

		Describes everything that can be set by a single value in the configuration file, so it's read, inherited, changed and
		shown to admins the same way everywhere. A new option has to be added only to the table of them.
	*/
	class ServerOption
	{
	public:
		/** @brief Default name of a server */
		static constexpr StringView DefaultServerName = StringView("{PlayerName}'s Server", 21, StringViewFlags::Global | StringViewFlags::NullTerminated);
		/** @brief Default welcome message */
		static constexpr StringView DefaultWelcomeMessage = StringView("Welcome to the {ServerName}!", 28, StringViewFlags::Global | StringViewFlags::NullTerminated);

		/** @brief Name in the configuration file */
		StringView Name;
		/** @brief Type of the value */
		ServerOptionType Type;
		/** @brief Flags */
		ServerOptionFlags Flags;
		/** @brief Lowest number, other ones are ignored */
		std::int64_t Min;
		/** @brief Highest number, other ones are ignored */
		std::int64_t Max;
		/** @brief Bits of the game modes that use it, see @ref IsUsedBy() */
		std::uint32_t GameModes;

		/** @brief Returns all options, in the order they have to be read in */
		static ArrayView<const ServerOption> GetAll();
		/** @brief Returns the option with the name, or `nullptr` if there's none */
		static const ServerOption* Find(StringView name);

		/** @brief Returns `true` if the option belongs to @ref RoundOptions */
		bool IsRound() const {
			return ((Flags & ServerOptionFlags::Round) == ServerOptionFlags::Round);
		}
		/** @brief Returns `true` if the option has the flag */
		bool HasFlag(ServerOptionFlags flag) const {
			return ((Flags & flag) == flag);
		}
		/** @brief Returns `true` if the option means anything in the game mode */
		bool IsUsedBy(MpGameMode gameMode) const {
			return ((GameModes & (1u << std::uint32_t(gameMode))) != 0);
		}

		/** @brief Reads the value, returns `false` and changes nothing if it isn't valid */
		bool Read(const JsonValue& value, ServerConfiguration& serverConfig) const;
		/** @brief Reads the value, only if @ref IsRound() */
		bool Read(const JsonValue& value, RoundOptions& round) const;
		/** @brief Writes the value, null if the game mode decides */
		void Write(const ServerConfiguration& serverConfig, JsonValue& value) const;
		/** @brief Writes the value, only if @ref IsRound() */
		void Write(const RoundOptions& round, JsonValue& value) const;
		/** @brief Copies the value */
		void Copy(const ServerConfiguration& source, ServerConfiguration& target) const;
		/** @brief Copies the value, only if @ref IsRound() */
		void Copy(const RoundOptions& source, RoundOptions& target) const;
		/** @brief Returns `true` if both have the same value */
		bool IsEqual(const ServerConfiguration& a, const ServerConfiguration& b) const;
		/** @brief Returns `true` if both have the same value, only if @ref IsRound() */
		bool IsEqual(const RoundOptions& a, const RoundOptions& b) const;

		/** @brief Sets every option to the value it has if it's not in the configuration */
		static void SetDefaults(ServerConfiguration& serverConfig, bool reforgedGameplay);
		/** @brief Reads all options of a configuration file, what isn't there stays as it was */
		static void ReadAll(const JsonValue& source, ServerConfiguration& serverConfig);
		/** @brief Reads the playlist of a configuration file if it has any, its entries inherit options that were read before */
		static void ReadPlaylist(const JsonValue& source, ServerConfiguration& serverConfig);
		/** @brief Reads an entry of a playlist, what isn't there is inherited, returns `false` if it can't be used */
		static bool ReadPlaylistEntry(const JsonValue& source, const RoundOptions& inherited, PlaylistEntry& entry);

		/** @brief Reads yes or no, also written as a number, returns `false` and changes nothing if it's something else */
		static bool TryGetBool(const JsonValue& value, bool& result);
		/** @brief Reads a number without its fractional part, also from yes or no, returns `false` and changes nothing if it's something else */
		static bool TryGetInteger(const JsonValue& value, std::int64_t& result);

		/** @brief Returns the name of the game mode as it's written in the configuration file */
		static StringView GameModeToName(MpGameMode gameMode);
		/** @brief Returns the game mode with the name or its abbreviation, letter case doesn't matter */
		static MpGameMode NameToGameMode(StringView name);

#ifndef DOXYGEN_GENERATING_OUTPUT
		// All of them are given RoundOptions or ServerConfiguration, by IsRound()
		bool (*ReadFunc)(const ServerOption& option, const JsonValue& value, void* target);
		void (*WriteFunc)(const void* source, JsonValue& value);
		void (*CopyFunc)(const void* source, void* target);
		bool (*IsEqualFunc)(const void* a, const void* b);
#endif
	};
}

#endif
