#pragma once

#if defined(WITH_ADMIN_PANEL) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "IPanelPage.h"
#include "../Windows/SurfaceInput.h"

namespace Jazz2::Multiplayer
{
	class NetworkManager;
}

namespace Jazz2::UI::Administration
{
	/**
		@brief Administration of a server inside of the game

		A window over the game with the state of the server, players, bans and admins. It works the same for the player who runs
		the server and for an admin connected to it, see @ref Jazz2::Multiplayer::AdminClient, and shows only what the admin has rights
		for. It isn't a part of a level, so it stays open when the level changes. The game goes on behind it. On some systems, its
		window can be dragged out of the game window, then the game can be played next to it.
	*/
	class AdminPanel : public IPanelContext
	{
	public:
		/** @brief Creates the panel without anything shown, see @ref OpenWindow() and @ref ShowPlayerMenu() */
		explicit AdminPanel(Jazz2::Multiplayer::NetworkManager& networkManager);
		~AdminPanel() override;

		AdminPanel(const AdminPanel&) = delete;
		AdminPanel& operator=(const AdminPanel&) = delete;

		/** @brief Starts watching the others, returns `false` if it's not possible */
		Function<bool()> OnStartSpectating;

		/** @brief Starts watching a player by its number in the level, returns `false` if it's not possible */
		Function<bool(std::uint32_t)> OnWatchPlayer;

		/** @brief Opens the window of the panel, or brings it to the front if it's open already */
		void OpenWindow();
		/** @brief Shows what can be done with a player of the level, also without the window of the panel, @p pos is a part of the game window */
		void ShowPlayerMenu(std::uint32_t playerActorId, Vector2f pos);

		/** @brief Returns `true` once the panel should be destroyed */
		bool IsClosed() const {
			return _isClosed;
		}
		/** @brief Returns `true` if the keyboard, or the gamepad with @p byGamepad, belongs to the panel, not to the game */
		bool TakesInput(bool byGamepad) const;
		/** @brief Returns `true` if the pointer is over the panel, or if nothing else can be used right now */
		bool TakesPointer() const;
		/** @brief Returns the number of the player in the level whose menu is shown, zero if there's none */
		std::uint32_t GetMarkedPlayer() const {
			return _markedPlayer;
		}
		/** @brief Returns what takes the input while the panel is open */
		SurfaceInput& GetInput() {
			return *_input;
		}
		/** @brief Called in every frame */
		void OnBeginFrame(float timeMult);
		/** @brief Called when the size of the window or the level changed, so the panel is over everything again */
		void OnInitializeViewport();

		AdminClient& GetClient() override;
		Surface& GetSurface() override;
		void Execute(AdminAction&& action, StringView successMessage, Function<void(StringView)>&& callback) override;
		ServerConfigDraft& GetDraft() override;
		const SmallVectorImpl<AdminLevel>* GetLevels() override;
		const SmallVectorImpl<AdminMutator>* GetMutators() override;
		void ReloadLevels() override;
		void InstallPack(StringView path) override;
		void AddPackToPlaylist(StringView packId) override;
		bool StartSpectating() override;
		bool WatchPlayer(std::uint32_t playerActorId) override;
		void MarkPlayer(std::uint32_t playerActorId, bool isMarked) override;
		void LogOut() override;

	private:
		struct Settings {
			// Zero chooses it by the system
			float UiScale;
			// In units, zero for the usual one
			Vector2f Size;
			Vector2f Position;
			bool HasPosition;
			// Out of the game window, the position is still relative to it
			bool IsDetached;

			bool operator==(const Settings& other) const {
				return (UiScale == other.UiScale && Size == other.Size && Position == other.Position && HasPosition == other.HasPosition && IsDetached == other.IsDetached);
			}
		};

		std::shared_ptr<AdminClient> _client;
		std::unique_ptr<Surface> _surface;
		std::unique_ptr<SurfaceInput> _input;
		SmallVector<std::unique_ptr<IPanelPage>, 0> _pages;
		IPanelPage* _page;
		Dialog* _window;
		Stack* _pageContainer;
		Settings _settings;
		// As they are in the file
		Settings _savedSettings;
		// Where the window was before the user moved it, in units
		Vector2f _unmovedSize;
		Vector2f _unmovedPosition;
		bool _isUnmovedDetached;
		// Whether the window is out of the game window, as of the last frame
		bool _isDetached;
		std::uint32_t _snapshotVersion;
		// Clicked in the level, the menu is shown once its data are known
		std::uint32_t _markedPlayer;
		std::uint32_t _wantedPlayer;
		Vector2f _wantedPlayerPos;
		float _wantedPlayerTime;
		// Until it's closed if nothing but messages is shown
		float _idleTime;
		ServerConfigDraft _draft;
		SmallVector<AdminLevel, 0> _levels;
		bool _hasLevels;
		bool _wantsLevels;
		bool _isWaitingForLevels;
		bool _areLevelsOutdated;				// The ones that are on their way
		float _levelsTime;						// Until they're asked for again
		SmallVector<AdminMutator, 0> _mutators;
		bool _hasMutators;
		bool _isWaitingForMutators;
		bool _isClosed;
		// Answers of the server can come after the panel was closed, they check whether it still exists
		std::shared_ptr<bool> _alive;

		void CreateWindow();
		// Whether the window is out of the game window
		bool IsDetached() const;
		void UpdateWantedPlayer(float timeMult);
		void OpenPage(IPanelPage& page);
		void SwitchPage(std::int32_t direction);
		// Closes the panel, but asks first if something wasn't applied
		void Close();
		// Bar with buttons for what was changed in the configuration
		void CreateDraftBar(Stack& content);
		void ShowApplyDialog();
		void Apply();
		void UpdateLevels(float timeMult);
		// The list of pages is above the page if there's no room next to it
		bool IsNarrow() const;
		void ChangeScale(std::int32_t direction);
		void UpdateScale();
		void LoadSettings();
		void SaveSettings();
		static String DescribeResult(AdminActionResult result);
	};
}

#endif
