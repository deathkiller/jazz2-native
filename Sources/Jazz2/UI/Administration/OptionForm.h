#pragma once

#if defined(WITH_ADMIN_PANEL) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "IPanelPage.h"
#include "../../Multiplayer/ServerOptions.h"

namespace Jazz2::UI::Administration
{
	/**
		@brief Options of a server that can be edited

		Built from the table of options, so the same form is used for the whole server, for an entry of the playlist and for the
		running round. What is edited is up to @ref OptionForm::Source.
	*/
	class OptionForm
	{
	public:
		/** @brief Values the form shows and changes, all of the functions are called in every frame */
		struct Source
		{
			/** @brief Returns the value that is used, null if the game mode decides */
			Function<void(const ServerOption&, JsonValue&)> GetValue;
			/** @brief Changes the value */
			Function<void(const ServerOption&, const JsonValue&)> SetValue;
			/** @brief Returns the value that would be used if it had none of its own, only for lists that are added to the inherited one, can be empty */
			Function<void(const ServerOption&, JsonValue&)> GetInheritedValue;
			/** @brief Returns `true` if the value isn't inherited, so it can be reset */
			Function<bool(const ServerOption&)> IsOwn;
			/** @brief Inherits the value again */
			Function<void(const ServerOption&)> ResetValue;
			/** @brief Lets the game mode decide about an optional value */
			Function<void(const ServerOption&)> UnsetValue;
			/** @brief Returns `false` if the game mode can't decide, because another value would be inherited, it always can if not set */
			Function<bool(const ServerOption&)> CanUnset;
			/** @brief Returns a short note shown after the value, can be empty */
			Function<String(const ServerOption&)> GetNote;
			/** @brief Returns `true` if the option should be there */
			Function<bool(const ServerOption&)> IsVisible;
			/** @brief Returns `true` if a secret option is set */
			Function<bool(const ServerOption&)> IsSecretSet;
			/** @brief Returns `true` if the values are only shown, they can be always changed if not set */
			Function<bool()> IsReadOnly;
			/** @brief Explains what the button that resets a value does */
			String ResetTooltip;
			/** @brief Whether only rules of a round are there */
			bool IsRoundOnly;

			Source();
		};

		OptionForm() = delete;

		/** @brief Adds the options to the content, each group under its title */
		static void Create(IPanelContext& context, Stack& content, const std::shared_ptr<Source>& source);
		/** @brief Returns the name of an option for people */
		static StringView GetLabel(const ServerOption& option);
		/** @brief Returns what an option does */
		static StringView GetDescription(const ServerOption& option);
		/** @brief Returns the value of an option for people */
		static String DescribeValue(const ServerOption& option, const JsonValue& value);
		/** @brief Returns the localized name of a game mode */
		static StringView GetGameModeTitle(MpGameMode gameMode);
		/** @brief Adds game modes to a menu */
		static void AddGameModeEntries(SmallVectorImpl<MenuEntry>& entries, Function<MpGameMode()>&& getter, Function<void(MpGameMode)>&& setter);
		/** @brief Adds a choice of a game mode */
		static Dropdown* AddGameMode(Stack& row, Function<MpGameMode()>&& getter, Function<void(MpGameMode)>&& setter);

	private:
		static void AddEditor(IPanelContext& context, Stack& row, const ServerOption& option, const std::shared_ptr<Source>& source);
		static void ShowSecretDialog(IPanelContext& context, const ServerOption& option, const std::shared_ptr<Source>& source);
		static void ShowEventsDialog(IPanelContext& context, const ServerOption& option, const std::shared_ptr<Source>& source);
		static void ShowMutatorsDialog(IPanelContext& context, const ServerOption& option, const std::shared_ptr<Source>& source);
		static String DescribeNumber(const ServerOption& option, std::int64_t value);
		static StringView GetUnit(const ServerOption& option, std::int64_t value);
	};
}

#endif
