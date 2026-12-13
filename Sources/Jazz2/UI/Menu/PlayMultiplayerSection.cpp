#include "PlayMultiplayerSection.h"

#if defined(WITH_MULTIPLAYER)

#include "EpisodeSelectSection.h"
#include "ServerSelectSection.h"

#include "../../../nCine/I18n.h"

#if defined(DEATH_TARGET_DOS) && defined(WITH_ONLINE_MULTIPLAYER)
#	include "SimpleMessageSection.h"
#	include "../../../nCine/Backends/Dos/DosNetwork.h"
#endif

namespace Jazz2::UI::Menu
{
#if defined(DEATH_TARGET_DOS) && defined(WITH_ONLINE_MULTIPLAYER)
	// The TCP/IP stack starts on first use, without a packet driver there is nothing to go online with
	static bool EnsureNetworkAvailable(IMenuContainer* root)
	{
		if (nCine::Backends::DosNetwork::EnsureInitialized()) {
			return true;
		}
		const char* error = nCine::Backends::DosNetwork::GetError();
		// TRANSLATORS: Error message on MS-DOS, the last line is the reason from the TCP/IP stack (in English)
		root->SwitchToSection<SimpleMessageSection>(_f("\f[c:#704a4a]Network is not available!\f[/c]\n\n\nLoad a packet driver for your network card before starting the game.\n\f[c:#707070]{}\f[/c]",
			error != nullptr ? error : ""), true);
		return false;
	}
#endif

	void PlayMultiplayerSection::OnShow(IMenuContainer* root)
	{
		MenuSection::OnShow(root);

		if (_content != nullptr) {
			return;
		}

		// TRANSLATORS: Header of Play Multiplayer section
		SetTitle(_("Play Multiplayer"));

		auto list = std::make_unique<ScrollView>();
#if defined(DEATH_TARGET_DOS) && defined(WITH_ONLINE_MULTIPLAYER)
		list->Add<ListItem>(_("Join Server"), [root]() {
			if (EnsureNetworkAvailable(root)) {
				root->SwitchToSection<ServerSelectSection>();
			}
		});
		list->Add<ListItem>(_("Create Public Server"), [root]() {
			if (EnsureNetworkAvailable(root)) {
				root->SwitchToSection<EpisodeSelectSection>(EpisodeSelectMode::OnlineMultiplayer, false);
			}
		});
		list->Add<ListItem>(_("Create Private Server"), [root]() {
			if (EnsureNetworkAvailable(root)) {
				root->SwitchToSection<EpisodeSelectSection>(EpisodeSelectMode::OnlineMultiplayer, true);
			}
		});
#elif defined(WITH_ONLINE_MULTIPLAYER)
		// TRANSLATORS: Menu item in Multiplayer section (join an existing online server)
		list->Add<ListItem>(_("Join Server"), [root]() { root->SwitchToSection<ServerSelectSection>(); });
#	if !defined(DEATH_TARGET_EMSCRIPTEN)
		// TRANSLATORS: Menu item in Multiplayer section (host a publicly listed online server)
		list->Add<ListItem>(_("Create Public Server"), [root]() { root->SwitchToSection<EpisodeSelectSection>(EpisodeSelectMode::OnlineMultiplayer, false); });
		// TRANSLATORS: Menu item in Multiplayer section (host a private online server)
		list->Add<ListItem>(_("Create Private Server"), [root]() { root->SwitchToSection<EpisodeSelectSection>(EpisodeSelectMode::OnlineMultiplayer, true); });
#	endif
#endif
#if defined(WITH_LOCAL_MULTIPLAYER)
		// TRANSLATORS: Menu item in Multiplayer section (local splitscreen multiplayer)
		list->Add<ListItem>(_("Create Local Splitscreen Game"), [root]() { root->SwitchToSection<EpisodeSelectSection>(EpisodeSelectMode::LocalMultiplayer); });
#endif
		SetContent(Death::move(list));
	}
}

#endif
