#include "EpisodeSelectSection.h"
#include "CustomLevelSelectSection.h"
#include "StartGameOptionsSection.h"
#include "MenuResources.h"
#include "../Font.h"
#include "../../PreferencesCache.h"
#include "../../Rendering/UpscaleRenderPass.h"

#if defined(WITH_AUDIO)
#	include "../../../nCine/ServiceLocator.h"
#	include "../../../nCine/Audio/IAudioDevice.h"
#endif

#if defined(WITH_MULTIPLAYER)
#	include "CreateServerOptionsSection.h"
#endif
#if defined(WITH_LOCAL_MULTIPLAYER)
#	include "CreateLocalGameOptionsSection.h"
#endif
#if defined(WITH_LEVEL_PACKS)
#	include "LevelPacksSection.h"
#	include "../../LevelPacks/LevelPackLibrary.h"
#	include "../../../nCine/Graphics/PngCodec.h"
#endif

#include <cstring>

#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Core/I18n.h>
#include <Utf8.h>

using namespace Jazz2::UI::Menu::Resources;

namespace Jazz2::UI::Menu
{
	// Row height matching the original section (ItemHeight * 4 / 5)
	static constexpr float RowHeight = 40 * 4 / 5;	// 32

	EpisodeSelectSection::EpisodeSelectSection(EpisodeSelectMode mode, bool privateServer)
		: _expandedAnimation(0.0f), _transitionTime(0.0f), _transitionFromEpisode(-1), _transitionFromEpisodeTime(0.0f),
			_animation(0.0f), _mode(mode), _privateServer(privateServer), _expanded(false), _shouldStart(false), _list(nullptr)
	{
		LoadEpisodes();
	}

#if defined(WITH_LEVEL_PACKS)
	static String GetLevelPackIds()
	{
		String result;
		for (const auto& pack : LevelPacks::LevelPackLibrary::Get().GetPacks()) {
			result += pack->Id + "/"_s;
		}
		return result;
	}
#endif

	void EpisodeSelectSection::LoadEpisodes()
	{
		_episodes.clear();
#if defined(WITH_LEVEL_PACKS)
		_levelPackIds = GetLevelPackIds();
#endif

		auto& resolver = ContentResolver::Get();

#if defined(WITH_AUDIO)
		// Twenty-odd episodes read from storage, each with a title and a backdrop to decode and upload - long
		// enough on a disc to starve a device fed once per frame (see IAudioDevice::BeginBlockingOperation())
		auto& audioDevice = theServiceLocator().GetAudioDevice();
		audioDevice.BeginBlockingOperation();
#endif

		// Search user "Content/Episodes/", "Content/Episodes/" and "Cache/Episodes/", the first file with a given name
		// wins, the same way as ContentResolver::GetEpisode() resolves it
		HashMap<String, bool> foundEpisodes;
		auto addEpisodesIn = [&](StringView path) {
			for (auto item : fs::Directory(fs::CombinePath(path, "Episodes"_s), fs::EnumerationOptions::SkipDirectories)) {
				if (foundEpisodes.try_emplace(String(fs::GetFileName(item)), true).second) {
					AddEpisode(item);
				}
			}
		};

		StringView userContentPath = resolver.GetUserContentPath();
		if (!userContentPath.empty()) {
			addEpisodesIn(userContentPath);
		}
		addEpisodesIn(resolver.GetContentPath());
		addEpisodesIn(resolver.GetCachePath());

#if defined(WITH_LEVEL_PACKS)
		// Episodes of level packs are named with "+", so they never take the place of another episode
		for (auto item : fs::Directory(fs::CombinePath(resolver.GetLevelPacksCachePath(), "Episodes"_s), fs::EnumerationOptions::SkipDirectories)) {
			if (fs::GetFileName(item).hasPrefix('+')) {
				AddEpisode(item);
			}
		}
#endif

#if defined(WITH_AUDIO)
		audioDevice.EndBlockingOperation();
#endif

		std::int32_t maxPosition = 0;
		for (const EpisodeData& item : _episodes) {
			if (maxPosition < item.Description.Position && item.Description.Position < UINT16_MAX - 2) {
				maxPosition = item.Description.Position;
			}
		}

		// Move all episodes with Position = 0 to the end of the list
		for (EpisodeData& item : _episodes) {
			if (item.Description.Position == 0) {
				item.Description.Position = ++maxPosition;
			}
		}

		nCine::sort(_episodes.begin(), _episodes.end(), [](const EpisodeData& a, const EpisodeData& b) -> bool {
			return (a.Description.Position < b.Description.Position);
		});

#if defined(WITH_LEVEL_PACKS)
		AddLevelPacksItem();
#endif
	}

#if defined(WITH_LEVEL_PACKS)
	void EpisodeSelectSection::AddLevelPacksItem()
	{
		// Right before the custom levels, or last if there are none
		std::size_t index = _episodes.size();
		for (std::size_t i = 0; i < _episodes.size(); i++) {
			if ((_episodes[i].Flags & EpisodeDataFlags::RedirectToCustomLevels) == EpisodeDataFlags::RedirectToCustomLevels) {
				index = i;
				break;
			}
		}

		EpisodeData item;
		item.Description.Name = ":level-packs"_s;
		// TRANSLATORS: Item in the episode list (Play Story section) that opens the list of level packs
		item.Description.DisplayName = _("Level Packs");
		item.Description.FirstLevel = ":level-packs"_s;
		item.Description.Position = UINT16_MAX;
		item.Flags = EpisodeDataFlags::RedirectToLevelPacks | EpisodeDataFlags::IsAvailable;
		_episodes.insert(_episodes.begin() + index, Death::move(item));
	}
#endif

	void EpisodeSelectSection::OnShow(IMenuContainer* root)
	{
		MenuSection::OnShow(root);

		if (_content != nullptr) {
#if defined(WITH_LEVEL_PACKS)
			// A pack could be installed or removed since then
			if (_levelPackIds == GetLevelPackIds()) {
				return;
			}
			_expanded = false;
			_transitionFromEpisode = -1;
			LoadEpisodes();
#else
			return;
#endif
		}

		auto list = std::make_unique<ScrollView>();
		// Episodes draw oversized title logos, so reserve a little extra space at the top and bottom of the scroll content
		list->ContentPadding = 6.0f;
		for (std::int32_t i = 0; i < (std::int32_t)_episodes.size(); i++) {
			std::int32_t row = i;
			auto* item = list->Add<CanvasWidget>(RowHeight);
			item->OnDrawContent = [this, row](IMenuContainer* r, Canvas* canvas, const Rectf& bounds, std::int32_t& charOffset, bool selected, float animation) {
				DrawEpisodeRow(r, canvas, bounds, charOffset, selected, row);
			};
			item->OnTouch = [this, row](Vector2i touchPos) {
				HandleTap(row, touchPos);
			};
		}
		_list = list.get();

		SetContent(Death::move(list));
	}

	void EpisodeSelectSection::OnUpdate(float timeMult)
	{
		if (_animation < 1.0f) {
			_animation = std::min(_animation + timeMult * 0.016f, 1.0f);
		}
		if (_content != nullptr) {
			// Drive the scroll view's momentum and item animations (navigation is handled here instead)
			_content->OnUpdate(timeMult);
		}

		if (_expanded && _expandedAnimation < 1.0f) {
			_expandedAnimation = std::min(_expandedAnimation + timeMult * 0.016f, 1.0f);
		}
		if (_transitionFromEpisode != -1) {
			_transitionFromEpisodeTime = lerpByTime(_transitionFromEpisodeTime, 0.0f, 0.07f, timeMult);
			if (std::abs(_transitionFromEpisodeTime) < 0.01f) {
				_transitionFromEpisode = -1;
			}
		}

		bool navUp, navDown, navSound;
		UpdateNavigation(timeMult, navUp, navDown, navSound);

		if (!_shouldStart) {
			if (_root->ActionHit(PlayerAction::Menu)) {
				_root->PlaySfx("MenuSelect"_s, 0.5f);
				_root->LeaveSection();
				return;
			} else if (!_episodes.empty()) {
				std::int32_t row = GetSelectedRow();
				if (_root->ActionHit(PlayerAction::Fire)) {
					ExecuteSelected();
				} else if (_root->ActionHit(PlayerAction::Left)) {
					if (_mode != EpisodeSelectMode::OnlineMultiplayer && _expanded) {
						_root->PlaySfx("MenuSelect"_s, 0.5f);
						_expanded = false;
						_expandedAnimation = 0.0f;
					}
				} else if (_root->ActionHit(PlayerAction::Right)) {
					if (_mode != EpisodeSelectMode::OnlineMultiplayer && !_expanded && row >= 0 && (_episodes[row].Flags & EpisodeDataFlags::CanContinue) == EpisodeDataFlags::CanContinue) {
						_root->PlaySfx("MenuSelect"_s, 0.5f);
						_expanded = true;
					}
				} else if (_episodes.size() > 1) {
					if (navUp) {
						if (navSound) _root->PlaySfx("MenuSelect"_s, 0.5f);
						_animation = 0.0f;
						_transitionFromEpisode = row;
						_transitionFromEpisodeTime = -1.0f;
						_expanded = false;
						_expandedAnimation = 0.0f;
						std::int32_t newRow = (row > 0 ? row - 1 : (std::int32_t)_episodes.size() - 1);
						_list->SetSelectedIndex(newRow, false);
					} else if (navDown) {
						if (navSound) _root->PlaySfx("MenuSelect"_s, 0.5f);
						_animation = 0.0f;
						_transitionFromEpisode = row;
						_transitionFromEpisodeTime = 1.0f;
						_expanded = false;
						_expandedAnimation = 0.0f;
						std::int32_t newRow = (row < (std::int32_t)_episodes.size() - 1 ? row + 1 : 0);
						_list->SetSelectedIndex(newRow, false);
					}
				}
			}
		} else {
			_transitionTime -= 0.025f * timeMult;
			if (_transitionTime <= 0.0f) {
				OnAfterTransition();
			}
		}
	}

	void EpisodeSelectSection::OnDraw(Canvas* canvas)
	{
		Recti contentBounds = _root->GetContentBounds();
		float centerX = contentBounds.X + contentBounds.W * 0.5f;
		float topLine = contentBounds.Y + 31.0f;
		float bottomLine = contentBounds.Y + contentBounds.H - 42.0f;

		_root->DrawMenuFrame(centerX, topLine, bottomLine);

		std::int32_t charOffset = 0;
		_root->DrawStringShadow(
#if defined(WITH_MULTIPLAYER)
			_mode == EpisodeSelectMode::LocalMultiplayer
				// TRANSLATORS: Header of the episode list in Play Multiplayer > Create Local Splitscreen Game section
				? _("Create Local Splitscreen Game")
				: (_mode == EpisodeSelectMode::OnlineMultiplayer
					? (_privateServer
						// TRANSLATORS: Header of the episode list in Play Multiplayer > Create Private Server section
						? _("Create Private Server")
						// TRANSLATORS: Header of the episode list in Play Multiplayer > Create Public Server section
						: _("Create Public Server"))
					// TRANSLATORS: Header of the episode list in Play Story section
					: _("Play Story")),
#else
			// TRANSLATORS: Header of the episode list in Play Story section
			_("Play Story"),
#endif
			charOffset, centerX, topLine - 21.0f, IMenuContainer::FontLayer, Alignment::Center, Colorf(0.46f, 0.46f, 0.46f, 0.5f),
			0.9f, 0.7f, 1.1f, 1.1f, 0.4f, 0.9f);
	}

	void EpisodeSelectSection::OnDrawClipped(Canvas* canvas)
	{
		if (_episodes.empty()) {
			Vector2i viewSize = canvas->ViewSize;
			std::int32_t charOffset = 0;
			_root->DrawStringShadow(_("No episode found!"), charOffset, viewSize.X * 0.5f, viewSize.Y * 0.55f, IMenuContainer::FontLayer,
				Alignment::Center, Colorf(0.62f, 0.44f, 0.34f, 0.5f), 0.9f, 0.4f, 0.6f, 0.6f, 0.8f, 0.88f);
			return;
		}

		// The backdrop stands behind the episode list, so it follows it: horizontally on the content bounds,
		// which the rows are laid out in, and vertically inside the safe area, which is where the list has
		// been pushed to. Identical to the view when no margins are set, which is the usual case.
		Rectf safeView = PreferencesCache::ApplySafeArea(
			Rectf(0.0f, 0.0f, (float)canvas->ViewSize.X, (float)canvas->ViewSize.Y), canvas->ViewSize);
		Recti contentBounds = _root->GetContentBounds();
		Vector2f backgroundCenter = Vector2f(contentBounds.X + contentBounds.W * 0.5f, safeView.Y + safeView.H * 0.7f);

		// A 4:3 television renders a taller view than the 16:9 layout these backdrops were composed against,
		// and a backdrop is drawn at its own pixel size - so on those consoles the extra lines were left as
		// bare background and the episode list ran off the bottom of the picture onto it. The difference is
		// given to the backdrop's height, which leaves its width (and so the list's margins) exactly as
		// composed; these are soft paintings drawn at 40% alpha, where a fifth more height has nothing to
		// see. Zero on every view that is not taller than the layout, which is every other platform. It is
		// the safe area's height that has to cover the list, not the screen's.
		const std::int32_t backgroundExtraHeight = std::max<std::int32_t>(0,
			(std::int32_t)safeView.H - Rendering::UpscaleRenderPass::ReferenceViewHeight);

		std::int32_t row = GetSelectedRow();
		bool inTransition = false;
		if (_transitionFromEpisode != -1 && _transitionFromEpisode != row) {
			auto& item = _episodes[_transitionFromEpisode];
			if (item.Description.BackgroundImage != nullptr) {
				Vector2f center = backgroundCenter;
				Vector2i backgroundSize = item.Description.BackgroundImage->GetSize();
				backgroundSize.Y += backgroundExtraHeight;

				float expandedAnimation2 = std::min(_expandedAnimation * 6.0f, 1.0f);
				float expandedAnimation3 = (expandedAnimation2 * expandedAnimation2 * (3.0f - 2.0f * expandedAnimation2));
				if (expandedAnimation3 > 0.0f) {
					backgroundSize += expandedAnimation3 * 100;
				}

				inTransition = true;
				_root->DrawSolid(center.X, center.Y, IMenuContainer::BackgroundLayer - 10, Alignment::Center, Vector2f(backgroundSize.X + 2.0f, backgroundSize.Y + 2.0f), Colorf(1.0f, 1.0f, 1.0f, 0.26f));
				float alpha = 0.4f - expandedAnimation3 * 0.1f;
				_root->DrawTexture(*item.Description.BackgroundImage, center.X, center.Y, IMenuContainer::BackgroundLayer - 1, Alignment::Center, Vector2f(backgroundSize.X, backgroundSize.Y), Colorf(alpha, alpha, alpha, 1.0f));
			}
		}

		if (row >= 0) {
			auto& item = _episodes[row];
			if (item.Description.BackgroundImage != nullptr) {
				Vector2f center = backgroundCenter;
				Vector2i backgroundSize = item.Description.BackgroundImage->GetSize();
				backgroundSize.Y += backgroundExtraHeight;

				float expandedAnimation2 = std::min(_expandedAnimation * 6.0f, 1.0f);
				float expandedAnimation3 = (expandedAnimation2 * expandedAnimation2 * (3.0f - 2.0f * expandedAnimation2));
				if (expandedAnimation3 > 0.0f) {
					backgroundSize += expandedAnimation3 * 100;
				}

				float transitionOffset = 0.0f, transitionAlpha = 1.0f;
				if (!inTransition) {
					_root->DrawSolid(center.X, center.Y, IMenuContainer::BackgroundLayer - 10, Alignment::Center, Vector2f(backgroundSize.X + 2.0f, backgroundSize.Y + 2.0f), Colorf(1.0f, 1.0f, 1.0f, 0.26f));
				} else {
					transitionOffset = 50.0f * _transitionFromEpisodeTime;
					transitionAlpha = 1.0f - 0.5 * std::abs(_transitionFromEpisodeTime);
				}

				float alpha = 0.4f - expandedAnimation3 * 0.1f;
				_root->DrawTexture(*item.Description.BackgroundImage, center.X, center.Y + transitionOffset, IMenuContainer::BackgroundLayer, Alignment::Center, Vector2f(backgroundSize.X, backgroundSize.Y), Colorf(alpha, alpha, alpha, transitionAlpha));
			}
		}

		WidgetSection::OnDrawClipped(canvas);
	}

	void EpisodeSelectSection::OnDrawOverlay(Canvas* canvas)
	{
		if (_shouldStart) {
			Vector2i viewSize = canvas->ViewSize;

			auto* command = canvas->RentRenderCommand();
			if (command->GetMaterial().SetShader(ContentResolver::Get().GetShader(PrecompiledShader::Transition))) {
				command->GetMaterial().ReserveUniformsDataMemory();
				command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
			}

			command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);

			auto* instanceBlock = command->GetMaterial().UniformBlock(Material::InstanceBlockName);
			instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatVector(Vector4f(1.0f, 0.0f, 1.0f, 0.0f).Data());
			instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatVector(Vector2f(static_cast<float>(viewSize.X), static_cast<float>(viewSize.Y)).Data());
			instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(Colorf(0.0f, 0.0f, 0.0f, _transitionTime).Data());

			command->SetTransformation(Matrix4x4f::Identity);
			command->SetLayer(999);

			canvas->DrawRenderCommand(command);
		}
	}

	void EpisodeSelectSection::OnTouchEvent(const nCine::TouchEvent& event, Vector2i viewSize)
	{
		if (_shouldStart) {
			return;
		}

		WidgetSection::OnTouchEvent(event, viewSize);
	}

	void EpisodeSelectSection::DrawEpisodeRow(IMenuContainer* root, Canvas* canvas, const Rectf& bounds, std::int32_t& charOffset, bool isSelected, std::int32_t row)
	{
		auto& item = _episodes[row];
		// From the row's own bounds rather than from the view, so the names stay over the backdrop (and inside
		// the frame) once the safe area has narrowed the content. The same thing when no margins are set.
		float centerX = bounds.X + bounds.W * 0.5f;
		float itemY = bounds.Y + bounds.H * 0.5f;

		if ((item.Flags & EpisodeDataFlags::IsMissing) == EpisodeDataFlags::IsMissing) {
			if (isSelected) {
				root->DrawStringGlow(item.Description.DisplayName, charOffset, centerX, itemY, IMenuContainer::FontLayer,
					Alignment::Center, Colorf(0.51f, 0.51f, 0.51f, 0.35f), 0.9f);
			} else {
				root->DrawStringShadow(item.Description.DisplayName, charOffset, centerX, itemY, IMenuContainer::FontLayer,
					Alignment::Center, Colorf(0.51f, 0.51f, 0.51f, 0.35f), 0.9f);
			}
		} else if (isSelected) {
			float size = 0.5f + Easing::OutElastic(_animation) * 0.6f;

			if ((item.Flags & EpisodeDataFlags::IsAvailable) == EpisodeDataFlags::IsAvailable || PreferencesCache::AllowCheatsUnlock) {
				float expandedAnimation2 = std::min(_expandedAnimation * 6.0f, 1.0f);
				float expandedAnimation3 = (expandedAnimation2 * expandedAnimation2 * (3.0f - 2.0f * expandedAnimation2));

				if (item.Description.TitleImage != nullptr) {
					Vector2i titleSize = item.Description.TitleImage->GetSize() / 2;
					root->DrawTexture(*item.Description.TitleImage, centerX, itemY + 2.2f, IMenuContainer::FontLayer + 8, Alignment::Center, Vector2f(titleSize.X, titleSize.Y) * size * (1.0f - expandedAnimation3 * 0.2f) * 1.02f, Colorf(0.0f, 0.0f, 0.0f, 0.26f - expandedAnimation3 * 0.1f), true);
					float alpha = 1.0f - expandedAnimation3 * 0.4f;
					root->DrawTexture(*item.Description.TitleImage, centerX, itemY, IMenuContainer::FontLayer + 10, Alignment::Center, Vector2f(titleSize.X, titleSize.Y) * size * (1.0f - expandedAnimation3 * 0.2f), Colorf(alpha, alpha, alpha, 1.0f), true);
				} else {
					Colorf nameColor = Font::RandomColor;
					nameColor.SetAlpha(0.5f - expandedAnimation3 * 0.15f);
					root->DrawStringGlow(item.Description.DisplayName, charOffset, centerX, itemY, IMenuContainer::FontLayer + 10,
						Alignment::Center, nameColor, size, 0.7f, 1.1f, 1.1f, 0.4f, 0.9f);
				}

				if (_mode != EpisodeSelectMode::OnlineMultiplayer && (item.Flags & EpisodeDataFlags::CanContinue) == EpisodeDataFlags::CanContinue) {
					float expandX = centerX + (item.Description.DisplayName.size() + 3) * 2.8f * size + (canvas->ViewSize.X >= 400 ? 40.0f : 0.0f);
					float moveX = expandedAnimation3 * -12.0f;
					root->DrawStringShadow(">"_s, charOffset, expandX + moveX, itemY, IMenuContainer::FontLayer + 20,
						Alignment::Right, Colorf(0.5f, 0.5f, 0.5f, 0.5f * std::min(1.0f, 0.6f + _animation)), 0.8f, 1.1f, 1.1f, 0.4f, 0.4f);

					if (_expanded) {
						float expandedAnimation4 = Easing::OutElastic(_expandedAnimation) * 0.8f;

						// TRANSLATORS: Menu subitem in Play Story section
						Vector2f textSize = root->MeasureString(_("Restart episode"), 0.8f, 0.8f);
						root->DrawStringShadow(_("Restart episode"), charOffset, expandX + textSize.X * 0.5f - 2.0f, itemY, IMenuContainer::FontLayer + 22,
							Alignment::Center, Colorf(0.62f, 0.44f, 0.34f, 0.5f * std::min(1.0f, 0.4f + expandedAnimation3)), expandedAnimation4, 0.4f, 0.6f, 0.6f, 0.6f, 0.8f);
					}
				}
			} else {
				std::int32_t prevEpisodeIndex = -1;
				if (!item.Description.PreviousEpisode.empty()) {
					for (std::int32_t j = 0; j < (std::int32_t)_episodes.size(); j++) {
						// The two sides of this comparison do not come from the same place: the name of an episode is
						// its file name, while the episode it names as its predecessor is a string stored inside the
						// file - and a file system is free to report a name in a case of its own (a bare ISO 9660 disc,
						// which is how the game ships on the PlayStation 2, reports every name upper-cased). Episode
						// names are identifiers, so they are compared as such, without case.
						if (StringUtils::equalsIgnoreCase(item.Description.PreviousEpisode, _episodes[j].Description.Name)) {
							prevEpisodeIndex = j;
							break;
						}
					}
				}

				root->DrawStringGlow(item.Description.DisplayName, charOffset, centerX, itemY, IMenuContainer::FontLayer + 10,
					Alignment::Center, Font::TransparentRandomColor, size, 0.7f, 1.1f, 1.1f, 0.4f, 0.9f);

				if (prevEpisodeIndex != -1) {
					// TRANSLATORS: Information in Play Story section that episode is locked because the previous episode is not complete
					root->DrawStringShadow(_f("You must complete \"{}\" first!", _episodes[prevEpisodeIndex].Description.DisplayName), charOffset, centerX, itemY, IMenuContainer::FontLayer + 20,
						Alignment::Center, Colorf(0.66f, 0.42f, 0.32f, std::min(0.5f, 0.2f + 2.0f * _animation)), 0.7f * size, 0.7f, 1.1f, 1.1f, 0.4f, 0.9f);
				} else {
					// TRANSLATORS: Information in Play Story section that episode is locked
					root->DrawStringShadow(_("Episode is locked!"), charOffset, centerX, itemY, IMenuContainer::FontLayer + 20,
						Alignment::Center, Colorf(0.66f, 0.42f, 0.32f, std::min(0.5f, 0.2f + 2.0f * _animation)), 0.7f * size, 0.7f, 1.1f, 1.1f, 0.4f, 0.9f);
				}
			}
		} else {
			root->DrawStringShadow(item.Description.DisplayName, charOffset, centerX, itemY, IMenuContainer::FontLayer,
				Alignment::Center, Font::DefaultColor, 0.9f);
		}

		if ((item.Flags & (EpisodeDataFlags::IsCompleted | EpisodeDataFlags::IsAvailable)) == (EpisodeDataFlags::IsCompleted | EpisodeDataFlags::IsAvailable)) {
			float size = (isSelected ? 0.5f + Easing::OutElastic(_animation) * 0.6f : 0.7f);
			float textWidth = item.Description.DisplayName.size() + 3;
			if (isSelected) {
				if (StringUtils::equalsIgnoreCase(item.Description.Name, "prince"_s) || StringUtils::equalsIgnoreCase(item.Description.Name, "share"_s)) {
					// "Formerly a Prince" & "Shareware Demo" title image is too narrow, so try to adjust it a bit
					textWidth *= 0.8f;
				} else if (StringUtils::equalsIgnoreCase(item.Description.Name, "flash"_s)) {
					// "Flashback" title image is too wide, so try to adjust it a bit
					textWidth *= 1.5f;
				}
			}
			float expandedAnimation2 = std::min(_expandedAnimation * 6.0f, 1.0f);
			float expandX = centerX - textWidth * 4.0f * (isSelected ? (size - (expandedAnimation2 * 0.12f)) : 1.1f) + 10.0f;
			root->DrawElement(EpisodeComplete, 0, expandX, itemY - 2.0f, IMenuContainer::MainLayer + (isSelected ? 20 : 10), Alignment::Right,
				((item.Flags & EpisodeDataFlags::CheatsUsed) == EpisodeDataFlags::CheatsUsed ? Colorf::Black : Colorf::White), size, size);
		}
	}

	void EpisodeSelectSection::ExecuteSelected()
	{
		std::int32_t row = GetSelectedRow();
		if (row < 0) {
			return;
		}
		auto& selectedItem = _episodes[row];
		if ((selectedItem.Flags & EpisodeDataFlags::IsMissing) == EpisodeDataFlags::IsMissing) {
			return;
		}

		if ((selectedItem.Flags & EpisodeDataFlags::IsAvailable) == EpisodeDataFlags::IsAvailable || PreferencesCache::AllowCheatsUnlock) {
			_root->PlaySfx("MenuSelect"_s, 0.6f);

			bool redirectToCustomLevels = ((selectedItem.Flags & EpisodeDataFlags::RedirectToCustomLevels) == EpisodeDataFlags::RedirectToCustomLevels);
#if defined(WITH_LEVEL_PACKS)
			if ((selectedItem.Flags & EpisodeDataFlags::RedirectToLevelPacks) == EpisodeDataFlags::RedirectToLevelPacks) {
				_root->SwitchToSection<LevelPacksSection>(_mode, _privateServer);
				return;
			}
#endif

#if defined(WITH_MULTIPLAYER)
			if (_mode == EpisodeSelectMode::OnlineMultiplayer) {
				// Online server hosting doesn't use the episode-continue feature; always start a fresh episode
				if (redirectToCustomLevels) {
					_root->SwitchToSection<CustomLevelSelectSection>(true, _privateServer, false);
				} else {
					_root->SwitchToSection<CreateServerOptionsSection>(String(selectedItem.Description.Name + '/' + selectedItem.Description.FirstLevel),
						selectedItem.Description.PreviousEpisode, _privateServer);
				}
				return;
			}
#endif

			if (redirectToCustomLevels) {
#if defined(WITH_MULTIPLAYER)
				if (_mode == EpisodeSelectMode::LocalMultiplayer) {
					_root->SwitchToSection<CustomLevelSelectSection>(true, false, true);
					return;
				}
#endif
				_root->SwitchToSection<CustomLevelSelectSection>();
				return;
			}

			// Both single-player and local splitscreen support continuing a saved episode
			if ((selectedItem.Flags & EpisodeDataFlags::CanContinue) == EpisodeDataFlags::CanContinue) {
				if (_expanded) {
					// Remove saved progress and restart the episode (falls through to the fresh-start routing below)
					PreferencesCache::RemoveEpisodeContinue(selectedItem.Description.Name);

					selectedItem.Flags &= ~EpisodeDataFlags::CanContinue;
					_expandedAnimation = 0.0f;
					_expanded = false;
				} else {
#if defined(WITH_LOCAL_MULTIPLAYER)
					if (_mode == EpisodeSelectMode::LocalMultiplayer) {
						// Resume the saved level as a local splitscreen game; the player setup (count/characters)
						// happens in the options section, which loads the saved progress for the first player
						auto* episodeContinue = PreferencesCache::GetEpisodeContinue(selectedItem.Description.Name);
						if (episodeContinue != nullptr) {
							_root->SwitchToSection<CreateLocalGameOptionsSection>(String(selectedItem.Description.Name + '/' + episodeContinue->LevelName),
								selectedItem.Description.PreviousEpisode, selectedItem.Description.Name);
							return;
						}
					}
#endif
					// Continue from the last level (single-player; resumes directly through OnAfterTransition)
					_shouldStart = true;
					_transitionTime = 1.0f;
					return;
				}
			}

			// Start the episode from its first level
#if defined(WITH_LOCAL_MULTIPLAYER)
			if (_mode == EpisodeSelectMode::LocalMultiplayer) {
				_root->SwitchToSection<CreateLocalGameOptionsSection>(String(selectedItem.Description.Name + '/' + selectedItem.Description.FirstLevel),
					selectedItem.Description.PreviousEpisode);
				return;
			}
#endif
			_root->SwitchToSection<StartGameOptionsSection>(String(selectedItem.Description.Name + '/' + selectedItem.Description.FirstLevel),
				selectedItem.Description.PreviousEpisode);
		}
	}

	void EpisodeSelectSection::HandleTap(std::int32_t newIndex, Vector2i touchPos)
	{
		if (newIndex < 0 || newIndex >= (std::int32_t)_episodes.size()) {
			return;
		}

		Vector2i viewSize = _root->GetViewSize();
		std::int32_t halfW = viewSize.X / 2;
		if (std::abs(touchPos.X - halfW) < 150) {
			if (GetSelectedRow() == newIndex) {
				bool onExpand = (touchPos.X > halfW + 100.0f && (_episodes[newIndex].Flags & EpisodeDataFlags::CanContinue) == EpisodeDataFlags::CanContinue);
				if (onExpand) {
					if (_expanded) {
						ExecuteSelected();
					} else {
						_root->PlaySfx("MenuSelect"_s, 0.5f);
						_expanded = true;
					}
				} else {
					if (_expanded) {
						_root->PlaySfx("MenuSelect"_s, 0.5f);
						_expanded = false;
						_expandedAnimation = 0.0f;
					} else {
						ExecuteSelected();
					}
				}
			} else {
				_root->PlaySfx("MenuSelect"_s, 0.5f);
				_animation = 0.0f;
				_expanded = false;
				_expandedAnimation = 0.0f;
				_list->SetSelectedIndex(newIndex, false);
			}
		}
	}

	void EpisodeSelectSection::OnAfterTransition()
	{
		std::int32_t row = GetSelectedRow();
		if (row < 0) {
			return;
		}
		auto& selectedItem = _episodes[row];
		auto* episodeContinue = PreferencesCache::GetEpisodeContinue(selectedItem.Description.Name);

		PlayerType players[] = { (PlayerType)((episodeContinue->State.DifficultyAndPlayerType >> 4) & 0x0f) };
		LevelInitialization levelInit(String(selectedItem.Description.Name + '/' + episodeContinue->LevelName), (GameDifficulty)(episodeContinue->State.DifficultyAndPlayerType & 0x0f),
			PreferencesCache::EnableReforgedGameplay, false, players);

		if ((episodeContinue->State.Flags & EpisodeContinuationFlags::CheatsUsed) == EpisodeContinuationFlags::CheatsUsed) {
			levelInit.CheatsUsed = true;
		}
		levelInit.ElapsedMilliseconds = episodeContinue->State.ElapsedMilliseconds;

		auto& firstPlayer = levelInit.PlayerCarryOvers[0];
		firstPlayer.Lives = episodeContinue->State.Lives;
		firstPlayer.FireTicks = episodeContinue->State.FireTicks;
		firstPlayer.Score = episodeContinue->State.Score;
		std::memcpy(firstPlayer.Gems, episodeContinue->State.Gems, sizeof(firstPlayer.Gems));
		std::memcpy(firstPlayer.Ammo, episodeContinue->State.Ammo, sizeof(firstPlayer.Ammo));
		std::memcpy(firstPlayer.WeaponUpgrades, episodeContinue->State.WeaponUpgrades, sizeof(firstPlayer.WeaponUpgrades));

		_root->ChangeLevel(Death::move(levelInit));
	}

	std::int32_t EpisodeSelectSection::GetSelectedRow() const
	{
		return (_list != nullptr ? _list->GetSelectedIndex() : -1);
	}

	void EpisodeSelectSection::AddEpisode(StringView episodeFile)
	{
		if (fs::GetExtension(episodeFile) != "j2e"_s) {
			return;
		}

		auto& resolver = ContentResolver::Get();
		std::optional<Episode> description = resolver.GetEpisodeByPath(episodeFile, true);
		if (description) {
#if defined(SHAREWARE_DEMO_ONLY)
			// Check if specified episode is unlocked, used only if compiled with SHAREWARE_DEMO_ONLY
			if (!PreferencesCache::IsEpisodeUnlocked(description->Name)) return;
#endif

			auto& episode = _episodes.emplace_back();
			episode.Description = Death::move(*description);
			episode.Flags = EpisodeDataFlags::None;

			if (episode.Description.FirstLevel == ":custom-levels"_s) {
				episode.Flags |= EpisodeDataFlags::RedirectToCustomLevels | EpisodeDataFlags::IsAvailable;
				// TRANSLATORS: Item in the episode list (Play Story section) that opens the list of custom levels
				episode.Description.DisplayName = _("Play Custom Levels");
			} else {
				if (!resolver.LevelExists(String(episode.Description.Name + '/' + episode.Description.FirstLevel))) {
					// Cannot find the first level of episode in dedicated directory, try to search also "unknown" directory
					if (resolver.LevelExists(String("unknown/"_s + episode.Description.FirstLevel))) {
						episode.Flags |= EpisodeDataFlags::LevelsInUnknownDirectory;
					} else {
						episode.Flags |= EpisodeDataFlags::IsMissing;
					}
				}

				if ((episode.Flags & EpisodeDataFlags::IsMissing) != EpisodeDataFlags::IsMissing) {
					if (!episode.Description.PreviousEpisode.empty()) {
						auto previousEpisodeEnd = PreferencesCache::GetEpisodeEnd(episode.Description.PreviousEpisode);
						if (previousEpisodeEnd != nullptr && (previousEpisodeEnd->Flags & EpisodeContinuationFlags::IsCompleted) == EpisodeContinuationFlags::IsCompleted) {
							episode.Flags |= EpisodeDataFlags::IsAvailable;
						}
					} else {
						episode.Flags |= EpisodeDataFlags::IsAvailable;
					}

					if ((episode.Flags & EpisodeDataFlags::IsAvailable) == EpisodeDataFlags::IsAvailable) {
						auto currentEpisodeEnd = PreferencesCache::GetEpisodeEnd(episode.Description.Name);
						if (currentEpisodeEnd != nullptr && (currentEpisodeEnd->Flags & EpisodeContinuationFlags::IsCompleted) == EpisodeContinuationFlags::IsCompleted) {
							episode.Flags |= EpisodeDataFlags::IsCompleted;
							if ((currentEpisodeEnd->Flags & EpisodeContinuationFlags::CheatsUsed) == EpisodeContinuationFlags::CheatsUsed) {
								episode.Flags |= EpisodeDataFlags::CheatsUsed;
							}
						}

						auto* episodeContinue = PreferencesCache::GetEpisodeContinue(episode.Description.Name);
						if (episodeContinue != nullptr) {
							episode.Flags |= EpisodeDataFlags::CanContinue;
						}
					}
				}
			}
		}
	}
}
