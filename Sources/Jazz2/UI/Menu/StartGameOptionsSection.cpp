#include "StartGameOptionsSection.h"
#include "MainMenu.h"
#include "MenuResources.h"
#include "../../PreferencesCache.h"

#include "../../../nCine/I18n.h"

#include <cstring>

#include <Utf8.h>

using namespace Jazz2::UI::Menu::Resources;

namespace Jazz2::UI::Menu
{
	StartGameOptionsSection::StartGameOptionsSection(StringView levelName, StringView previousEpisodeName)
		: _levelName(levelName), _previousEpisodeName(previousEpisodeName), _selectedIndex(2),
			_availableCharacters(3), _selectedPlayerType(0), _selectedDifficulty(1), _lastPlayerType(0), _lastDifficulty(0),
			_imageTransition(1.0f), _animation(0.0f), _transitionTime(0.0f), _shouldStart(false)
	{
		// TRANSLATORS: Menu item to select player character (Jazz, Spaz, Lori)
		_items[(std::int32_t)Item::Character].Name = _("Character");
		// TRANSLATORS: Menu item to select difficulty
		_items[(std::int32_t)Item::Difficulty].Name = _("Difficulty");
		// TRANSLATORS: Menu item to start selected episode/level
		_items[(std::int32_t)Item::Start].Name = _("Start");
	}

	void StartGameOptionsSection::OnShow(IMenuContainer* root)
	{
		MenuSection::OnShow(root);

		_animation = 0.0f;

		if (auto* mainMenu = runtime_cast<MainMenu>(_root)) {
			auto* res = mainMenu->_metadata->FindAnimation(LoriExistsCheck);
			_availableCharacters = (res != nullptr ? 3 : 2);
		}
	}

	void StartGameOptionsSection::OnUpdate(float timeMult)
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
				if (_selectedIndex == (std::int32_t)Item::Character) {
					StartImageTransition();
					_selectedPlayerType = (_selectedPlayerType > 0 ? _selectedPlayerType - 1 : _availableCharacters - 1);
					_root->PlaySfx("MenuSelect"_s, 0.5f);
				} else if (_selectedIndex == (std::int32_t)Item::Difficulty) {
					if (_selectedDifficulty > 0) {
						StartImageTransition();
						_selectedDifficulty--;
						_root->PlaySfx("MenuSelect"_s, 0.5f);
					}
				}
			} else if (_root->ActionHit(PlayerAction::Right)) {
				if (_selectedIndex == (std::int32_t)Item::Character) {
					StartImageTransition();
					_selectedPlayerType = (_selectedPlayerType < _availableCharacters - 1 ? _selectedPlayerType + 1 : 0);
					_root->PlaySfx("MenuSelect"_s, 0.5f);
				} else if (_selectedIndex == (std::int32_t)Item::Difficulty) {
					if (_selectedDifficulty < 3 - 1) {
						StartImageTransition();
						_selectedDifficulty++;
						_root->PlaySfx("MenuSelect"_s, 0.4f);
					}
				}
			} else if (_root->ActionHit(PlayerAction::Up)) {
				_root->PlaySfx("MenuSelect"_s, 0.5f);
				_animation = 0.0f;
				if (_selectedIndex > 0) {
					_selectedIndex--;
				} else {
					_selectedIndex = (std::int32_t)Item::Count - 1;
				}
			} else if (_root->ActionHit(PlayerAction::Down)) {
				_root->PlaySfx("MenuSelect"_s, 0.5f);
				_animation = 0.0f;
				if (_selectedIndex < (std::int32_t)Item::Count - 1) {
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

	void StartGameOptionsSection::OnDraw(Canvas* canvas)
	{
		Vector2i viewSize = canvas->ViewSize;

		// This section places itself against the view instead of going through the content bounds, so it takes
		// the safe area off itself. Vertically only: the menu keeps the whole width of the screen (see
		// MenuContainerBase::UpdateContentBounds), and the character art is placed as a fraction of the
		// horizontal middle, which a narrowed one would drag inwards with it.
		Rectf safeView = PreferencesCache::ApplySafeArea(Rectf(0.0f, 0.0f, (float)viewSize.X, (float)viewSize.Y), viewSize);
		Vector2f center = Vector2f(viewSize.X * 0.5f, safeView.Y + safeView.H * 0.5f * 0.86f);

		// This section is laid out in absolute pixels, which a panel as small as the PSP's 480x272 cannot
		// fit: the 176x165 character art would reach into the left option column and "Start" would end up
		// on the bottom edge. Shrinking the art block and the spacing by the same factors keeps the
		// composition proportionally what it is on a large view. The threshold is the one the other
		// sections and MenuContainerBase::UpdateContentBounds() already use.
		bool compactLayout = (viewSize.Y < 300);
		float artZoom = (compactLayout ? 0.6f : 1.0f);
		float itemSpacing = (compactLayout ? 52.0f : 60.0f);
		float subItemOffset = (compactLayout ? 22.0f : 28.0f);
		float columnScale = (compactLayout ? 0.7f : 1.0f);
		if (compactLayout) {
			// The rows keep nearly their full-size rhythm, so the block is anchored higher instead: the
			// panel's header ends at 38 px and its footer starts at 250, and leaving the slack above the
			// first row is what balances the two margins
			center.Y = safeView.Y + safeView.H * 0.33f;
		}
		// Vertical middle of the row block, which is where the character art is centred - the 1.4x of the
		// anchor lands there on a full-size view. Measured from the top of the safe area rather than from the
		// top of the screen, or the top margin would be multiplied along with the anchor.
		float artCenterY = (compactLayout ? center.Y + itemSpacing + 3.0f : safeView.Y + (center.Y - safeView.Y) * 1.4f);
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

		_root->DrawElement(MenuDim, 0, artX, artCenterY, IMenuContainer::ShadowLayer - 2, Alignment::Center, Colorf::White, 24.0f * artZoom, 36.0f * artZoom);

		_root->DrawElement(selectedDifficultyImage, _selectedDifficulty, artX, artCenterY + 3.0f, IMenuContainer::ShadowLayer, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.2f * _imageTransition), 0.88f * artZoom, 0.88f * artZoom);

		if (_imageTransition < 1.0f) {
			AnimState lastDifficultyImage;
			switch (_lastPlayerType) {
				default:
				case 0: lastDifficultyImage = MenuDifficultyJazz; break;
				case 1: lastDifficultyImage = MenuDifficultySpaz; break;
				case 2: lastDifficultyImage = MenuDifficultyLori; break;
			}
			_root->DrawElement(lastDifficultyImage, _lastDifficulty, artX, artCenterY, IMenuContainer::MainLayer, Alignment::Center, Colorf(1.0f, 1.0f, 1.0f, 1.0f - _imageTransition), 0.88f * artZoom, 0.88f * artZoom);
		}

		_root->DrawElement(selectedDifficultyImage, _selectedDifficulty, artX, artCenterY, IMenuContainer::MainLayer, Alignment::Center, Colorf(1.0f, 1.0f, 1.0f, _imageTransition), 0.88f * artZoom, 0.88f * artZoom);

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

			if (i == (std::int32_t)Item::Character) {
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
					offset = 50.0f * columnScale;
					spacing = 100.0f * columnScale;
				} else {
					offset = 100.0f * columnScale;
					spacing = (300.0f / _availableCharacters) * columnScale;
				}

				for (std::int32_t j = 0; j < _availableCharacters; j++) {
					float x = center.X - offset + j * spacing;
					if (_selectedPlayerType == j) {
						_root->DrawStringGlow(playerTypes[j], charOffset, x, center.Y + subItemOffset, IMenuContainer::FontLayer,
							Alignment::Center, playerColors[j], 1.0f, 0.4f, 0.9f, 0.9f, 0.8f, 0.9f);
					} else {
						_root->DrawStringShadow(playerTypes[j], charOffset, x, center.Y + subItemOffset, IMenuContainer::FontLayer,
							Alignment::Center, Font::DefaultColor, 0.8f, 0.0f, 4.0f, 4.0f, 0.4f, 0.9f);
					}
				}

				if (_selectedIndex == i) {
					_root->DrawMenuArrows(charOffset, center.X, center.Y + subItemOffset, _animation, 50.0f * columnScale);
				}

				_items[i].TouchY = center.Y + subItemOffset;
			} else if (i == (std::int32_t)Item::Difficulty) {
				// TRANSLATORS: Options for Difficulty item before starting an episode/level, shown side by side, keep them short
				const StringView difficultyTypes[] = { _("Easy"), _("Medium"), _("Hard") };
				float spacing = 100.0f * columnScale;

				for (std::int32_t j = 0; j < std::int32_t(arraySize(difficultyTypes)); j++) {
					if (_selectedDifficulty == j) {
						_root->DrawStringGlow(difficultyTypes[j], charOffset, center.X + (j - 1) * spacing, center.Y + subItemOffset, IMenuContainer::FontLayer,
							Alignment::Center, Colorf(0.45f, 0.45f, 0.45f, 0.5f), 1.0f, 0.4f, 0.9f, 0.9f, 0.8f, 0.9f);
					} else {
						_root->DrawStringShadow(difficultyTypes[j], charOffset, center.X + (j - 1) * spacing, center.Y + subItemOffset, IMenuContainer::FontLayer,
							Alignment::Center, Font::DefaultColor, 0.8f, 0.0f, 4.0f, 4.0f, 0.9f);
					}
				}

				if (_selectedIndex == i) {
					_root->DrawMenuArrows(charOffset, center.X, center.Y + subItemOffset, _animation, 50.0f * columnScale);
				}

				_items[i].TouchY = center.Y + subItemOffset;
				center.Y += 6.0f;
			} else {
				_items[i].TouchY = center.Y;
			}

			center.Y += itemSpacing;
		}
	}

	void StartGameOptionsSection::OnDrawOverlay(Canvas* canvas)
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

	void StartGameOptionsSection::OnTouchEvent(const nCine::TouchEvent& event, Vector2i viewSize)
	{
		if (!_shouldStart && event.Type == TouchEventType::Down) {
			std::int32_t pointerIndex = event.FindPointerIndex(event.ActionId);
			if (pointerIndex != -1) {
				float x = event.Pointers[pointerIndex].X * (float)viewSize.X;
				float y = event.Pointers[pointerIndex].Y * (float)viewSize.Y;
				float halfWidth = viewSize.X * 0.5f;
				// Has to follow the compact layout of OnDraw() one to one, otherwise the hit areas would
				// no longer line up with where the columns and rows are actually drawn
				float layoutScale = MenuLayout::Blend(0.7f, 1.0f, viewSize);

				if (y < 80.0f * layoutScale) {
					_root->PlaySfx("MenuSelect"_s, 0.5f);
					_root->LeaveSection();
					return;
				}

				for (std::int32_t i = 0; i < (std::int32_t)Item::Count; i++) {
					if (std::abs(x - halfWidth) < 150.0f * layoutScale && std::abs(y - _items[i].TouchY) < 30.0f * layoutScale) {
						switch ((Item)i) {
							case Item::Character: {
								std::int32_t selectedSubitem;
								if (_availableCharacters == 2) {
									selectedSubitem = (x < halfWidth ? 0 : 1);
								} else {
									selectedSubitem = (x < halfWidth - 50.0f * layoutScale ? 0 : (x > halfWidth + 50.0f * layoutScale ? 2 : 1));
								}
								if (_selectedPlayerType != selectedSubitem) {
									StartImageTransition();
									_selectedPlayerType = selectedSubitem;
									_root->PlaySfx("MenuSelect"_s, 0.5f);
								}
								break;
							}
							case Item::Difficulty: {
								std::int32_t selectedSubitem = (x < halfWidth - 50.0f * layoutScale ? 0 : (x > halfWidth + 50.0f * layoutScale ? 2 : 1));
								if (_selectedDifficulty != selectedSubitem) {
									StartImageTransition();
									_selectedDifficulty = selectedSubitem;
									_root->PlaySfx("MenuSelect"_s, 0.5f);
								}
								break;
							}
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

	void StartGameOptionsSection::ExecuteSelected()
	{
		if (_selectedIndex == (std::int32_t)Item::Start) {
			_root->PlaySfx("MenuSelect"_s, 0.6f);

			_shouldStart = true;
			_transitionTime = 1.0f;
		}
	}

	void StartGameOptionsSection::OnAfterTransition()
	{
		bool playTutorial = (!PreferencesCache::TutorialCompleted && _levelName == "prince/castle1"_s);
		if (playTutorial && !ContentResolver::Get().LevelExists("prince/trainer"_s)) {
			LOGW("Tutorial level \"prince/trainer.j2l\" not found, skipping tutorial");
			playTutorial = false;
		}

		LevelInitialization levelInit((playTutorial ? "prince/trainer"_s : StringView(_levelName)), (GameDifficulty)((std::int32_t)GameDifficulty::Easy + _selectedDifficulty),
			PreferencesCache::EnableReforgedGameplay, false, (PlayerType)((std::int32_t)PlayerType::Jazz + _selectedPlayerType));

		if (!_previousEpisodeName.empty()) {
			auto previousEpisodeEnd = PreferencesCache::GetEpisodeEnd(_previousEpisodeName);
			if (previousEpisodeEnd != nullptr) {
				// Set CheatsUsed to true if cheats were used in the previous episode or the previous episode is not completed
				if ((previousEpisodeEnd->Flags & EpisodeContinuationFlags::CheatsUsed) == EpisodeContinuationFlags::CheatsUsed ||
					(previousEpisodeEnd->Flags & EpisodeContinuationFlags::IsCompleted) != EpisodeContinuationFlags::IsCompleted) {
					levelInit.CheatsUsed = true;
				}
				levelInit.ElapsedMilliseconds = previousEpisodeEnd->ElapsedMilliseconds;

				auto& firstPlayer = levelInit.PlayerCarryOvers[0];
				if (previousEpisodeEnd->Lives > 0) {
					firstPlayer.Lives = previousEpisodeEnd->Lives;
				}
				firstPlayer.Score = previousEpisodeEnd->Score;
				std::memcpy(firstPlayer.Gems, previousEpisodeEnd->Gems, sizeof(firstPlayer.Gems));
				std::memcpy(firstPlayer.Ammo, previousEpisodeEnd->Ammo, sizeof(firstPlayer.Ammo));
				std::memcpy(firstPlayer.WeaponUpgrades, previousEpisodeEnd->WeaponUpgrades, sizeof(firstPlayer.WeaponUpgrades));
			} else {
				// Set CheatsUsed to true if the previous episode is not completed
				levelInit.CheatsUsed = true;
			}
		}

		if (PreferencesCache::EnableReforgedGameplay && _levelName.hasSuffix("/xmas1"_s)) {
			levelInit.LastExitType = ExitType::Warp | ExitType::Frozen;
		}

		if (PreferencesCache::AllowCheatsLives) {
			levelInit.PlayerCarryOvers[0].Lives = PlayerCarryOver::InfiniteLives;
			levelInit.CheatsUsed = true;
		}

		_root->ChangeLevel(Death::move(levelInit));
	}

	void StartGameOptionsSection::StartImageTransition()
	{
		_lastPlayerType = _selectedPlayerType;
		_lastDifficulty = _selectedDifficulty;
		_imageTransition = 0.0f;
	}
}
