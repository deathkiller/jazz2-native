#pragma once

#if defined(WITH_ADMIN_PANEL) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../Windows/Dialogs.h"
#include "../Windows/Menu.h"
#include "../Windows/Surface.h"
#include "../Windows/VirtualList.h"
#include "../Windows/Widgets.h"
#include "../../Multiplayer/AdminClient.h"
#include "../../Multiplayer/ServerConfigDraft.h"

#include <memory>

namespace Jazz2::UI::Administration
{
#ifndef DOXYGEN_GENERATING_OUTPUT
	using namespace Jazz2::Multiplayer;
	using namespace Jazz2::UI::Windows;
#endif

	/** @brief What pages of @ref AdminPanel need of it */
	class IPanelContext
	{
	public:
		virtual ~IPanelContext() = default;

		/** @brief Returns what the panel talks to */
		virtual AdminClient& GetClient() = 0;
		/** @brief Returns the surface the panel is shown on */
		virtual Surface& GetSurface() = 0;
		/** @brief Does something and shows how it ended, @p callback is called only if it was done */
		virtual void Execute(AdminAction&& action, StringView successMessage, Function<void(StringView)>&& callback = {}) = 0;
		/** @brief Returns the configuration with changes that weren't applied yet */
		virtual ServerConfigDraft& GetDraft() = 0;
		/** @brief Returns all levels of the server, or `nullptr` if they aren't known yet, they're asked for then */
		virtual const SmallVectorImpl<AdminLevel>* GetLevels() = 0;
		/** @brief Returns all mutators of the server, or `nullptr` if they aren't known yet, they're asked for then */
		virtual const SmallVectorImpl<AdminMutator>* GetMutators() = 0;
		/** @brief Called when the levels of the server have changed, so they're asked for again, and mutators with them */
		virtual void ReloadLevels() = 0;
		/** @brief Installs a level pack from an archive on this device */
		virtual void InstallPack(StringView path) = 0;
		/** @brief Opens the page with the playlist and lets the admin choose which levels of a level pack to add */
		virtual void AddPackToPlaylist(StringView packId) = 0;
		/** @brief Starts watching the others, returns `false` if it's not possible */
		virtual bool StartSpectating() = 0;
		/** @brief Starts watching a player by its number in the level, returns `false` if it's not possible */
		virtual bool WatchPlayer(std::uint32_t playerActorId) = 0;
		/** @brief Marks a player in the level by its number while something is shown for it, or not anymore */
		virtual void MarkPlayer(std::uint32_t playerActorId, bool isMarked) = 0;
		/** @brief Logs the player out as an admin and closes the panel */
		virtual void LogOut() = 0;
	};

	/**
		@brief Page of @ref AdminPanel

		It exists as long as the panel, only its elements are created when it's opened. So it remembers what was picked or
		searched for, and can be sure that its elements never outlive it.
	*/
	class IPanelPage
	{
	public:
		virtual ~IPanelPage() = default;

		/** @brief Returns which page it is */
		virtual AdminPage GetPage() const = 0;
		/** @brief Returns the title */
		virtual StringView GetTitle() const = 0;
		/** @brief Creates the elements */
		virtual void Create(Stack& content) = 0;
		/** @brief Called before the elements are destroyed, because another page is opened, a window of the page can still be shown */
		virtual void OnLeave() {}
		/** @brief Called with new data of the page, also right after @ref Create() if there are some already */
		virtual void OnSnapshot(const AdminSnapshot& snapshot) = 0;
		/** @brief Called when a player was chosen elsewhere, such as in the level */
		virtual void SelectPlayer(StringView uniquePlayerId) {}
		/** @brief Lets the admin choose which levels of a level pack to add */
		virtual void AddLevelsOfPack(StringView packId) {}
	};

	/** @brief Creates the page with the state of the server */
	std::unique_ptr<IPanelPage> CreateOverviewPage(IPanelContext& context);
	/** @brief Creates the page with connected players and those who left */
	std::unique_ptr<IPanelPage> CreatePlayersPage(IPanelContext& context);
	/** @brief Creates the page with bans, mutes and the whitelist */
	std::unique_ptr<IPanelPage> CreateBansPage(IPanelContext& context);
	/** @brief Creates the page with the running round */
	std::unique_ptr<IPanelPage> CreateRoundPage(IPanelContext& context);
	/** @brief Creates the page with the playlist */
	std::unique_ptr<IPanelPage> CreatePlaylistPage(IPanelContext& context);
	/** @brief Creates the page with options of the server */
	std::unique_ptr<IPanelPage> CreateOptionsPage(IPanelContext& context);
	/** @brief Creates the page with messages the server shows by itself */
	std::unique_ptr<IPanelPage> CreateAnnouncementsPage(IPanelContext& context);
	/** @brief Creates the page with installed level packs */
	std::unique_ptr<IPanelPage> CreatePacksPage(IPanelContext& context);
	/** @brief Creates the page with admin groups and listed admins */
	std::unique_ptr<IPanelPage> CreateAdminsPage(IPanelContext& context);
	/** @brief Creates the page with the log of admins */
	std::unique_ptr<IPanelPage> CreateLogPage(IPanelContext& context);

	/** @brief Shared parts of the pages */
	struct PanelParts
	{
		PanelParts() = delete;

		/** @brief Shows a window that has to be closed before anything else can be used */
		static void ShowModal(Surface& surface, std::unique_ptr<Dialog>&& dialog, Element* focus = nullptr);
		/** @brief Asks a question, @p callback is called only if it's confirmed */
		static void Confirm(Surface& surface, StringView title, StringView text, StringView confirmText, Function<void()>&& callback);
		/**
		 * @brief Adds a choice of how long something lasts, the time in seconds is kept in @p durationSecs, zero is without an end
		 *
		 * If it's @ref AdminEntryEdit::KeepDuration, that can be chosen too, @p secsLeft is how long it still lasts then.
		 */
		static void AddDuration(Form& form, const std::shared_ptr<std::int64_t>& durationSecs, bool endsWithServer, std::int64_t secsLeft = 0);
		/** @brief Height of a row of a list with two lines, in units */
		static constexpr float TwoLineRowHeight = Theme::RowHeight * 2.0f + 5.0f;
		/** @brief Draws the background of a row with two lines and returns where they are */
		static void DrawTwoLineRow(Painter& painter, const Rectf& row, bool picked, float hover, Rectf& upper, Rectf& lower);
		/** @brief Draws a text at the right of a row and leaves the rest of the row for what is at the left */
		static void DrawRightText(Painter& painter, Rectf& row, StringView text, const Colorf& color);
		/** @brief Returns `true` if the text contains all words of the filter, letter case doesn't matter */
		static bool MatchesFilter(StringView text, StringView filter);
		/** @brief Adds a list that scrolls and takes all the room left */
		static VirtualList* AddList(Stack& content, bool followsEnd = false);
		/** @brief Returns `true` if the admin can change the configuration, otherwise it's only shown */
		static bool CanChangeConfig(IPanelContext& context);
		/** @brief Tells which files the configuration includes, because only the root one can be changed */
		static void AddIncludeNotice(IPanelContext& context, Stack& content);
		/** @brief Describes the state of the round and how long it still lasts */
		static String DescribeRound(std::uint8_t state, std::uint32_t secsLeft);
		/** @brief Returns the level with the name, or `nullptr` if there's none or if the levels aren't known yet */
		static const AdminLevel* FindLevel(IPanelContext& context, StringView levelName);
		/** @brief Returns `true` if it's known that the server doesn't have the level */
		static bool IsLevelMissing(IPanelContext& context, StringView levelName);
		/**
		 * @brief Lets the admin choose a level, or more of them
		 *
		 * @p callback is also given the game mode, `Unknown` if none was chosen. With @p packId, only levels of the level pack are offered.
		 * It opens where the level @p current is.
		 */
		static void ShowLevelPicker(IPanelContext& context, bool allowsSeveral, Function<void(ArrayView<const String>, MpGameMode)>&& callback, bool offersGameMode = false,
			StringView packId = {}, StringView current = {});
		/** @brief Returns `true` if the player is still on the server and something can be done with it */
		static bool IsConnected(const AdminPlayer& player);
		/** @brief Shows everything that can be done with a player, @p pos is in pixels of the surface */
		static void ShowPlayerMenu(IPanelContext& context, const AdminPlayer& player, std::uint8_t teamCount, Vector2f pos);
		/** @brief Lets a muted player write messages again, or asks for how long and why another one should be muted */
		static void ToggleMute(IPanelContext& context, const AdminPlayer& player);
		/** @brief Asks whether a player should be disconnected */
		static void AskKick(IPanelContext& context, const AdminPlayer& player);
		/** @brief Asks for a message for a player and sends it */
		static void AskMessage(IPanelContext& context, StringView uniquePlayerId, StringView playerName);
		/** @brief Asks for how long and why a player should be muted */
		static void AskMute(IPanelContext& context, StringView uniquePlayerId, StringView playerName);
		/** @brief Asks for what should be banned, for how long and why, @p address is empty if it isn't known */
		static void AskBan(IPanelContext& context, StringView uniquePlayerId, StringView playerName, StringView address);
	};
}

#endif
