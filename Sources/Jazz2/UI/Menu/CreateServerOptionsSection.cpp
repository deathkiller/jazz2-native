#include "CreateServerOptionsSection.h"

#if defined(WITH_MULTIPLAYER)

#include "MainMenu.h"
#include "MenuResources.h"
#include "MultiplayerGameModeSelectSection.h"
#include "SimpleMessageSection.h"
#include "../../PreferencesCache.h"
#include "../../Multiplayer/NetworkManager.h"
#include "../../Multiplayer/ServerConfigStore.h"

#include "../../../nCine/Base/Random.h"

#include <Core/I18n.h>
#include <IO/FileSystem.h>
#include <Utf8.h>

using namespace Jazz2::Multiplayer;
using namespace Jazz2::UI::Menu::Resources;

namespace Jazz2::UI::Menu
{
	CreateServerOptionsSection::CreateServerOptionsSection(StringView levelName, StringView previousEpisodeName, bool privateServer)
		: _levelName(levelName), _previousEpisodeName(previousEpisodeName), _selectedIndex((int32_t)Item::Start),
			_availableCharacters(3), _selectedPlayerType(0), _selectedDifficulty(1), _lastPlayerType(0), _lastDifficulty(0),
			_imageTransition(1.0f), _animation(0.0f), _transitionTime(0.0f), _privateServer(privateServer), _shouldStart(false)
#if defined(DEATH_TARGET_PSP)
			, _adhocMode(false)
#endif
	{
		if (levelName.hasPrefix("unknown/"_s)) {
			// Custom level
			_gameMode = MpGameMode::Battle;
		} else {
			// Episode
			_gameMode = MpGameMode::Cooperation;
		}

		// TRANSLATORS: Menu item to select player character (Jazz, Spaz, Lori)
		_items[(int32_t)Item::Character].Name = _("Character");
		// TRANSLATORS: Menu item to select game mode
		_items[(int32_t)Item::GameMode].Name = _("Game Mode");
#if defined(DEATH_TARGET_PSP)
		// TRANSLATORS: Menu item to select Wi-Fi or ad hoc connection (PSP only)
		_items[(int32_t)Item::Connection].Name = _("Connection");
#endif
		// TRANSLATORS: Menu item to create server with selected settings
		_items[(int32_t)Item::Start].Name = _("Create Server");
	}

	void CreateServerOptionsSection::OnShow(IMenuContainer* root)
	{
		MenuSection::OnShow(root);

		_animation = 0.0f;

		if (auto* mainMenu = runtime_cast<MainMenu>(_root)) {
			auto* res = mainMenu->_metadata->FindAnimation(LoriExistsCheck);
			_availableCharacters = (res != nullptr ? 3 : 2);
		}
	}

	void CreateServerOptionsSection::OnUpdate(float timeMult)
	{
		if (_animation < 1.0f) {
			_animation = std::min(_animation + timeMult * 0.016f, 1.0f);
		}

		if (_imageTransition < 1.0f) {
			_imageTransition += timeMult * 0.1f;

			if (_imageTransition > 1.0f) {
				_imageTransition = 1.0f;
			}
		}

		if (!_shouldStart) {
			if (_root->ActionHit(PlayerAction::Fire)) {
				ExecuteSelected();
			} else if (_root->ActionHit(PlayerAction::Left)) {
				if (_selectedIndex == 0) {
					if (_selectedPlayerType > 0) {
						StartImageTransition();
						_selectedPlayerType--;
					} else {
						StartImageTransition();
						_selectedPlayerType = _availableCharacters - 1;
					}
					_root->PlaySfx("MenuSelect"_s, 0.5f);
				}
#if defined(DEATH_TARGET_PSP)
				else if (_selectedIndex == (int32_t)Item::Connection) {
					_adhocMode = !_adhocMode;
					_root->PlaySfx("MenuSelect"_s, 0.5f);
				}
#endif
				/*else if (_selectedIndex == 1) {
					if (_selectedDifficulty > 0) {
						StartImageTransition();
						_selectedDifficulty--;
						_root->PlaySfx("MenuSelect"_s, 0.5f);
					}
				}*/
			} else if (_root->ActionHit(PlayerAction::Right)) {
				if (_selectedIndex == 0) {
					if (_selectedPlayerType < _availableCharacters - 1) {
						StartImageTransition();
						_selectedPlayerType++;
					} else {
						StartImageTransition();
						_selectedPlayerType = 0;
					}
					_root->PlaySfx("MenuSelect"_s, 0.5f);
				}
#if defined(DEATH_TARGET_PSP)
				else if (_selectedIndex == (int32_t)Item::Connection) {
					_adhocMode = !_adhocMode;
					_root->PlaySfx("MenuSelect"_s, 0.5f);
				}
#endif
				/*else if (_selectedIndex == 1) {
					if (_selectedDifficulty < 3 - 1) {
						StartImageTransition();
						_selectedDifficulty++;
						_root->PlaySfx("MenuSelect"_s, 0.4f);
					}
				}*/
			} else if (_root->ActionHit(PlayerAction::Up)) {
				_root->PlaySfx("MenuSelect"_s, 0.5f);
				_animation = 0.0f;
				if (_selectedIndex > 0) {
					_selectedIndex--;
				} else {
					_selectedIndex = (int32_t)Item::Count - 1;
				}
			} else if (_root->ActionHit(PlayerAction::Down)) {
				_root->PlaySfx("MenuSelect"_s, 0.5f);
				_animation = 0.0f;
				if (_selectedIndex < (int32_t)Item::Count - 1) {
					_selectedIndex++;
				} else {
					_selectedIndex = 0;
				}
			} else if (_root->ActionHit(PlayerAction::Menu)) {
				_root->PlaySfx("MenuSelect"_s, 0.6f);
				_root->LeaveSection();
			}
		} else {
			_transitionTime -= 0.025f * timeMult;
			if (_transitionTime <= 0.0f) {
				OnAfterTransition();
			}
		}
	}

	void CreateServerOptionsSection::OnDraw(Canvas* canvas)
	{
		Vector2i viewSize = canvas->ViewSize;

		// Placed against the view instead of through the content bounds, so it takes the safe area off itself
		// - vertically only, as StartGameOptionsSection does and for the same reasons
		Rectf safeView = PreferencesCache::ApplySafeArea(Rectf(0.0f, 0.0f, (float)viewSize.X, (float)viewSize.Y), viewSize);
		Vector2f center = Vector2f(viewSize.X * 0.5f, safeView.Y + safeView.H * 0.5f * 0.8f);
		// Vertical middle of the row block, where the character art is centred. Measured from the top of the
		// safe area, or the top margin would be multiplied along with the anchor.
		float artCenterY = safeView.Y + (center.Y - safeView.Y) * 1.4f;
		// Within the menu, which a view wider than 16:9 keeps in the middle
		Recti contentBounds = _root->GetContentBounds();
		float artX = contentBounds.X + contentBounds.W * 0.18f;

		AnimState selectedDifficultyImage;
		switch (_selectedPlayerType) {
			default:
			case 0: selectedDifficultyImage = MenuDifficultyJazz; break;
			case 1: selectedDifficultyImage = MenuDifficultySpaz; break;
			case 2: selectedDifficultyImage = MenuDifficultyLori; break;
		}

		_root->DrawElement(MenuDim, 0, artX, artCenterY, IMenuContainer::ShadowLayer - 2, Alignment::Center, Colorf::White, 24.0f, 36.0f);

		_root->DrawElement(selectedDifficultyImage, _selectedDifficulty, artX, artCenterY + 3.0f, IMenuContainer::ShadowLayer, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.2f * _imageTransition), 0.88f, 0.88f);

		if (_imageTransition < 1.0f) {
			AnimState lastDifficultyImage;
			switch (_lastPlayerType) {
				default:
				case 0: lastDifficultyImage = MenuDifficultyJazz; break;
				case 1: lastDifficultyImage = MenuDifficultySpaz; break;
				case 2: lastDifficultyImage = MenuDifficultyLori; break;
			}
			_root->DrawElement(lastDifficultyImage, _lastDifficulty, artX, artCenterY, IMenuContainer::MainLayer, Alignment::Center, Colorf(1.0f, 1.0f, 1.0f, 1.0f - _imageTransition), 0.88f, 0.88f);
		}

		_root->DrawElement(selectedDifficultyImage, _selectedDifficulty, artX, artCenterY, IMenuContainer::MainLayer, Alignment::Center, Colorf(1.0f, 1.0f, 1.0f, _imageTransition), 0.88f, 0.88f);

		std::int32_t charOffset = 0;
		for (std::int32_t i = 0; i < (std::int32_t)Item::Count; i++) {
		    if (_selectedIndex == i) {
		        float size = 0.5f + Easing::OutElastic(_animation) * 0.6f;

		        _root->DrawStringGlow(_items[i].Name, charOffset, center.X, center.Y, IMenuContainer::FontLayer + 10,
		            Alignment::Center, Font::RandomColor, size, 0.7f, 1.1f, 1.1f, 0.4f, 0.9f);
		    } else {
		        _root->DrawStringShadow(_items[i].Name, charOffset, center.X, center.Y, IMenuContainer::FontLayer,
					Alignment::Center, Font::DefaultColor, 0.9f);
		    }

		    if (i == 0) {
		        constexpr const StringView playerTypes[] = { "Jazz"_s, "Spaz"_s, "Lori"_s };
		        constexpr Colorf playerColors[] = {
		            Colorf(0.2f, 0.45f, 0.2f, 0.5f),
		            Colorf(0.45f, 0.27f, 0.22f, 0.5f),
		            Colorf(0.5f, 0.45f, 0.22f, 0.5f)
		        };

		        float offset, spacing;
		        if (_availableCharacters == 1) {
		            offset = 0.0f;
		            spacing = 0.0f;
		        } else if (_availableCharacters == 2) {
		            offset = 50.0f;
		            spacing = 100.0f;
		        } else {
		            offset = 100.0f;
		            spacing = 300.0f / _availableCharacters;
		        }

		        for (std::int32_t j = 0; j < _availableCharacters; j++) {
		            float x = center.X - offset + j * spacing;
		            if (_selectedPlayerType == j) {
		                _root->DrawStringGlow(playerTypes[j], charOffset, x, center.Y + 28.0f, IMenuContainer::FontLayer,
							Alignment::Center, playerColors[j], 1.0f, 0.4f, 0.9f, 0.9f, 0.8f, 0.9f);
		            } else {
		                _root->DrawStringShadow(playerTypes[j], charOffset, x, center.Y + 28.0f, IMenuContainer::FontLayer,
							Alignment::Center, Font::DefaultColor, 0.8f, 0.0f, 4.0f, 4.0f, 0.4f, 0.9f);
		            }
		        }

		        _root->DrawStringShadow("<"_s, charOffset, center.X - (100.0f + 40.0f), center.Y + 28.0f, IMenuContainer::FontLayer,
					Alignment::Center, Font::DefaultColor, 0.7f);
		        _root->DrawStringShadow(">"_s, charOffset, center.X + (100.0f + 40.0f), center.Y + 28.0f, IMenuContainer::FontLayer,
					Alignment::Center, Font::DefaultColor, 0.7f);

				_items[i].TouchY = center.Y + 28.0f;
		    } else if (i == 1) {
				StringView gameModeString;
				switch (_gameMode) {
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::Battle: gameModeString = _("Battle"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::TeamBattle: gameModeString = _("Team Battle"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::Race: gameModeString = _("Race"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::TeamRace: gameModeString = _("Team Race"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::TreasureHunt: gameModeString = _("Treasure Hunt"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::TeamTreasureHunt: gameModeString = _("Team Treasure Hunt"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::CaptureTheFlag: gameModeString = _("Capture The Flag"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::Cooperation: gameModeString = _("Cooperation"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::RoastTag: gameModeString = _("Roast Tag"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::LastRabbitStanding: gameModeString = _("Last Rabbit Standing"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::ExtendedLastRabbitStanding: gameModeString = _("Extended Last Rabbit Standing"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::Pestilence: gameModeString = _("Pestilence"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::TeamLastRabbitStanding: gameModeString = _("Team Last Rabbit Standing"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::Jailbreak: gameModeString = _("Jailbreak"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::DeathCaptureTheFlag: gameModeString = _("Death Capture The Flag"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::FlagRun: gameModeString = _("Flag Run"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::Domination: gameModeString = _("Domination"); break;
					// TRANSLATORS: Option for Game Mode item in Create Server section
					case MpGameMode::HeadHunters: gameModeString = _("Head Hunters"); break;
					default: break;
				}

				_root->DrawStringShadow(gameModeString, charOffset, center.X, center.Y + 28.0f, IMenuContainer::FontLayer,
					Alignment::Center, Font::DefaultColor, 0.8f, 0.0f, 4.0f, 4.0f, 0.9f);

				_items[i].TouchY = center.Y + 28.0f;
				center.Y += 6.0f;
			}
#if defined(DEATH_TARGET_PSP)
			else if (i == (int32_t)Item::Connection) {
				// TRANSLATORS: Transport mode in Create Server section on PSP, local wireless connection between consoles
				StringView connectionString = (_adhocMode ? _("Ad hoc") : _("Wi-Fi"));
				_root->DrawStringShadow(connectionString, charOffset, center.X, center.Y + 28.0f, IMenuContainer::FontLayer,
					Alignment::Center, Font::DefaultColor, 0.8f, 0.0f, 4.0f, 4.0f, 0.9f);
				_root->DrawStringShadow("<"_s, charOffset, center.X - (100.0f + 40.0f), center.Y + 28.0f, IMenuContainer::FontLayer,
					Alignment::Center, Font::DefaultColor, 0.7f);
				_root->DrawStringShadow(">"_s, charOffset, center.X + (100.0f + 40.0f), center.Y + 28.0f, IMenuContainer::FontLayer,
					Alignment::Center, Font::DefaultColor, 0.7f);

				_items[i].TouchY = center.Y + 28.0f;
				center.Y += 6.0f;
			}
#endif
			else {
				_items[i].TouchY = center.Y;
			}

			center.Y += 60.0f;
		}
	}

	void CreateServerOptionsSection::OnDrawOverlay(Canvas* canvas)
	{
		if (_shouldStart) {
			auto command = canvas->RentRenderCommand();
			if (command->GetMaterial().SetShader(ContentResolver::Get().GetShader(PrecompiledShader::Transition))) {
				command->GetMaterial().ReserveUniformsDataMemory();
				command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
			}

			command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);

			auto instanceBlock = command->GetMaterial().UniformBlock(Material::InstanceBlockName);
			instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatVector(Vector4f(1.0f, 0.0f, 1.0f, 0.0f).Data());
			instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatVector(Vector2f(static_cast<float>(canvas->ViewSize.X), static_cast<float>(canvas->ViewSize.Y)).Data());
			instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(Colorf(0.0f, 0.0f, 0.0f, _transitionTime).Data());

			command->SetTransformation(Matrix4x4f::Identity);
			command->SetLayer(999);

			canvas->DrawRenderCommand(command);
		}
	}

	void CreateServerOptionsSection::OnTouchEvent(const nCine::TouchEvent& event, Vector2i viewSize)
	{
		if (!_shouldStart && event.Type == TouchEventType::Down) {
			std::int32_t pointerIndex = event.FindPointerIndex(event.ActionId);
			if (pointerIndex != -1) {
				float x = event.Pointers[pointerIndex].X * (float)viewSize.X;
				float y = event.Pointers[pointerIndex].Y * (float)viewSize.Y;
				float halfWidth = viewSize.X * 0.5f;

				// The band above the rows that takes a tap back, which moves down with them (see OnDraw)
				float backBand = PreferencesCache::GetSafeAreaInset(SafeAreaEdge::Top, viewSize) + 80.0f;
				if (y < backBand) {
					_root->PlaySfx("MenuSelect"_s, 0.5f);
					_root->LeaveSection();
					return;
				}

				for (std::int32_t i = 0; i < (std::int32_t)Item::Count; i++) {
					if (std::abs(x - halfWidth) < 150.0f && std::abs(y - _items[i].TouchY) < 30.0f) {
						switch (i) {
							case 0: {
								std::int32_t selectedSubitem;
								if (_availableCharacters == 2) {
									selectedSubitem = (x < halfWidth ? 0 : 1);
								} else {
									selectedSubitem = (x < halfWidth - 50.0f ? 0 : (x > halfWidth + 50.0f ? 2 : 1));
								}
								if (_selectedPlayerType != selectedSubitem) {
									StartImageTransition();
									_selectedPlayerType = selectedSubitem;
									_root->PlaySfx("MenuSelect"_s, 0.5f);
								}
								break;
							}
							/*case 1: {
								std::int32_t selectedSubitem = (x < halfWidth - 50.0f ? 0 : (x > halfWidth + 50.0f ? 2 : 1));
								if (_selectedDifficulty != selectedSubitem) {
									StartImageTransition();
									_selectedDifficulty = selectedSubitem;
									_root->PlaySfx("MenuSelect"_s, 0.5f);
								}
								break;
							}*/
							default: {
								if (_selectedIndex == i) {
									ExecuteSelected();
								} else {
									_root->PlaySfx("MenuSelect"_s, 0.5f);
									_animation = 0.0f;
									_selectedIndex = i;
								}
								break;
							}
						}
						break;
					}
				}
			}
		}
	}

	Jazz2::Multiplayer::MpGameMode CreateServerOptionsSection::GetGameMode() const
	{
		return _gameMode;
	}

	void CreateServerOptionsSection::SetGameMode(Jazz2::Multiplayer::MpGameMode value)
	{
		_gameMode = value;
	}

	void CreateServerOptionsSection::ExecuteSelected()
	{
		switch (_selectedIndex) {
			case (std::int32_t)Item::GameMode: {
				if (_levelName.hasPrefix("unknown/"_s)) {
					_root->PlaySfx("MenuSelect"_s, 0.6f);
					_root->SwitchToSection<MultiplayerGameModeSelectSection>();
				}
				break;
			}
			case (std::int32_t)Item::Start: {
				_root->PlaySfx("MenuSelect"_s, 0.6f);

				_shouldStart = true;
				_transitionTime = 1.0f;
				break;
			}
		}
	}

	void CreateServerOptionsSection::OnAfterTransition()
	{
		ServerInitialization serverInit;
		serverInit.Configuration = NetworkManager::CreateDefaultServerConfiguration();
		const auto& saved = serverInit.Configuration.Saved;
		if (serverInit.Configuration.IsIncomplete || (saved != nullptr && saved->Files.empty() &&
			fs::FileExists(fs::CombinePath(PreferencesCache::GetDirectory(), serverInit.Configuration.FilePath)))) {
			// The defaults have no password, bans nor admins, so they can't stand in for a file that is only damaged
			_shouldStart = false;
			_transitionTime = 0.0f;
			_root->SwitchToSection<SimpleMessageSection>(_("\f[c:#704a4a]Cannot create the server!\f[/c]\n\n\nServer configuration cannot be read.\nPlease review the file and try it again."), true);
			return;
		}
		serverInit.Configuration.GameMode = _gameMode;
		serverInit.Configuration.IsPrivate = _privateServer;
#if defined(DEATH_TARGET_PSP)
		serverInit.Configuration.AdhocMode = _adhocMode;
#endif

		serverInit.InitialLevel.IsLocalSession = false;
		serverInit.InitialLevel.LevelName = _levelName;
		serverInit.InitialLevel.IsReforged = PreferencesCache::EnableReforgedGameplay;
		serverInit.InitialLevel.PlayerCarryOvers[0].Type = (PlayerType)((int32_t)PlayerType::Jazz + _selectedPlayerType);

		if (_levelName == FromPlaylist) {
			if (serverInit.Configuration.PlaylistIndex < 0 || serverInit.Configuration.PlaylistIndex >= serverInit.Configuration.Playlist.size()) {
				serverInit.Configuration.PlaylistIndex = 0;
			}
			if (serverInit.Configuration.RandomizePlaylist) {
				Random().Shuffle<PlaylistEntry>(serverInit.Configuration.Playlist);
			}
			if (serverInit.Configuration.Playlist.empty()) {
				_shouldStart = false;
				_transitionTime = 0.0f;
				_root->SwitchToSection<SimpleMessageSection>(_("\f[c:#704a4a]Cannot create the server!\f[/c]\n\n\nPlaylist is not properly configured.\nPlease review server configuration and try it again."), true);
				return;
			}
		} else if (_gameMode == MpGameMode::Cooperation) {
			serverInit.Configuration.PlaylistIndex = -1;

			if (!_previousEpisodeName.empty()) {
				auto previousEpisodeEnd = PreferencesCache::GetEpisodeEnd(_previousEpisodeName);
				if (previousEpisodeEnd != nullptr) {
					// Set CheatsUsed to true if cheats were used in the previous episode or the previous episode is not completed
					if ((previousEpisodeEnd->Flags & EpisodeContinuationFlags::CheatsUsed) == EpisodeContinuationFlags::CheatsUsed ||
						(previousEpisodeEnd->Flags & EpisodeContinuationFlags::IsCompleted) != EpisodeContinuationFlags::IsCompleted) {
						serverInit.InitialLevel.CheatsUsed = true;
					}

					auto& firstPlayer = serverInit.InitialLevel.PlayerCarryOvers[0];
					// Lives aren't carried over, they are unlimited online
					firstPlayer.Score = previousEpisodeEnd->Score;
					std::memcpy(firstPlayer.Gems, previousEpisodeEnd->Gems, sizeof(firstPlayer.Gems));
					std::memcpy(firstPlayer.Ammo, previousEpisodeEnd->Ammo, sizeof(firstPlayer.Ammo));
					std::memcpy(firstPlayer.WeaponUpgrades, previousEpisodeEnd->WeaponUpgrades, sizeof(firstPlayer.WeaponUpgrades));
				} else {
					// Set CheatsUsed to true if the previous episode is not completed
					serverInit.InitialLevel.CheatsUsed = true;
				}
			}

			if (PreferencesCache::EnableReforgedGameplay && _levelName.hasSuffix("/xmas1"_s)) {
				serverInit.InitialLevel.LastExitType = ExitType::Warp | ExitType::Frozen;
			}
		} else {
			serverInit.Configuration.PlaylistIndex = -1;
		}

		if (!_root->CreateServer(Death::move(serverInit))) {
			_shouldStart = false;
			_transitionTime = 0.0f;
			_root->SwitchToSection<SimpleMessageSection>(_("\f[c:#704a4a]Cannot create the server!\f[/c]\n\n\nPlease verify that no other server\nis running on that port and try it again."), true);
		}
	}

	void CreateServerOptionsSection::StartImageTransition()
	{
		_lastPlayerType = _selectedPlayerType;
		_lastDifficulty = _selectedDifficulty;
		_imageTransition = 0.0f;
	}
}

#endif