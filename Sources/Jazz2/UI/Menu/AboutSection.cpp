#include "AboutSection.h"
#include "MenuResources.h"

#include "../../../nCine/Application.h"

#include <Core/I18n.h>

// Rendering backend (RHI) currently compiled in. The non-OpenGL backends take precedence; the OpenGL family
// backend reports which of its profiles was built (see `NCINE_RHI_GL_PROFILE`).
#if defined(WITH_RHI_SOFTWARE)
#	define _i1a "\nSoftware renderer"
#elif defined(WITH_RHI_D3D11)
#	define _i1a "\nDirect3D 11"
#elif defined(WITH_RHI_VULKAN)
#	define _i1a "\nVulkan"
#elif defined(WITH_RHI_METAL)
#	define _i1a "\nMetal"
#elif defined(WITH_RHI_GXM)
#	define _i1a "\nGXM"
#elif defined(WITH_RHI_GS)
#	define _i1a "\nGS (fixed-function)"
#elif defined(WITH_RHI_GX)
#	define _i1a "\nGX (fixed-function)"
#elif defined(WITH_RHI_PVR)
#	define _i1a "\nPowerVR (fixed-function)"
#elif defined(WITH_RHI_GU)
#	define _i1a "\nGU (fixed-function)"
#elif defined(WITH_RHI_PICA)
#	define _i1a "\nPICA200 (fixed-function)"
#elif defined(WITH_RHI_RDP)
#	define _i1a "\nRDP (fixed-function)"
#elif defined(WITH_RHI_LEGACYGL)
#	define _i1a "\nOpenGL 1.x (fixed-function)"
#elif defined(WITH_RHI_RSX)
#	define _i1a "\nRSX"
#elif defined(WITH_RHI_GX2)
#	define _i1a "\nGX2"
#elif defined(RHI_GL_PROFILE_ES2)
#	define _i1a "\nOpenGL│ES 2.0"
#elif defined(RHI_GL_PROFILE_ES3)
#	if defined(DEATH_TARGET_EMSCRIPTEN)
#		define _i1a "\nWebGL 2.0"
#	else
#		define _i1a "\nOpenGL│ES 3.0"
#	endif
#else
#	define _i1a "\nOpenGL 3.3"
#endif

// Both backends that own their presented surface's pixel format additionally report the optional
// 16-bit (RGB565) framebuffer mode (`NCINE_RHI_USE_FB16`)
#if defined(RHI_USE_FB16)
#	define _i1 _i1a " (16-bit)"
#else
#	define _i1 _i1a
#endif

#if defined(DEATH_TARGET_WINDOWS_RT)
#	define _i2 " (UWP)"
#else
#	define _i2 ""
#endif

#if defined(DEATH_CPU_USE_RUNTIME_DISPATCH)
#	if defined(DEATH_CPU_USE_IFUNC)
#		define _i3 " · GNU IF\f[h:82]UNC\f[/h]"
#	else
#		define _i3 " · \f[h:86]CPU Runtime Dispatch\f[/h]"
#	endif
#else
#	define _i3 ""
#endif

// OpenGL implementation attribution - only meaningful when the OpenGL family backend is active
#if defined(WITH_RHI_GL) && defined(WITH_ANGLE)
#	define _i4 "\nANGLE \f[c:#707070]· \f[h:80]https://github.com/google/angle\f[/h]\f[/c]"
#elif defined(WITH_RHI_GL) && defined(DEATH_TARGET_WINDOWS_RT)
#	define _i4 "\nMesa \f[c:#707070]· \f[h:80]https://gitlab.freedesktop.org/mesa/mesa\f[/h]\f[/c]"
#else
#	define _i4 ""
#endif

#if defined(WITH_GLFW)
#	if defined(EMSCRIPTEN_USE_PORT_CONTRIB_GLFW3)
#		define _i5 "\nGLFW/contrib \f[c:#707070]· \f[h:80]https://github.com/pongasoft/emscripten-glfw\f[/h]\f[/c]"
#	else
#		define _i5 "\nGLFW \f[c:#707070]· \f[h:80]https://www.glfw.org/\f[/h]\f[/c]"
#	endif
#elif defined(WITH_QT5)
#	define _i5 "\nQt5 \f[c:#707070]· \f[h:80]https://www.qt.io/\f[/h]\f[/c]"
#elif defined(WITH_SDL3)
#	define _i5 "\nSDL3 \f[c:#707070]· \f[h:80]https://www.libsdl.org/\f[/h]\f[/c]"
#elif defined(WITH_SDL2)
#	define _i5 "\nSDL2 \f[c:#707070]· \f[h:80]https://www.libsdl.org/\f[/h]\f[/c]"
// The consoles have no windowing library: their window, input and audio backends sit directly on the SDK, which
// is what is credited here (the rendering backend above sits on it as well)
#elif defined(WITH_N64)
#	define _i5 "\nlibdragon \f[c:#707070]· \f[h:80]https://github.com/DragonMinded/libdragon\f[/h]\f[/c]"
#elif defined(WITH_DC)
#	define _i5 "\nKallistiOS \f[c:#707070]· \f[h:80]https://github.com/KallistiOS/KallistiOS\f[/h]\f[/c]"
#elif defined(WITH_OGC)
#	define _i5 "\nlibogc \f[c:#707070]· \f[h:80]https://github.com/devkitPro/libogc\f[/h]\f[/c]"
#elif defined(WITH_CTR)
#	define _i5 "\nlibctru \f[c:#707070]· \f[h:80]https://github.com/devkitPro/libctru\f[/h]\f[/c]\ncitro3d \f[c:#707070]· \f[h:80]https://github.com/devkitPro/citro3d\f[/h]\f[/c]"
#elif defined(WITH_PS2)
#	define _i5 "\nps2sdk \f[c:#707070]· \f[h:80]https://github.com/ps2dev/ps2sdk\f[/h]\f[/c]"
#elif defined(WITH_PS3)
#	define _i5 "\nPSL1GHT \f[c:#707070]· \f[h:80]https://github.com/ps3dev/PSL1GHT\f[/h]\f[/c]"
#elif defined(WITH_PSP)
#	define _i5 "\npspsdk \f[c:#707070]· \f[h:80]https://github.com/pspdev/pspsdk\f[/h]\f[/c]"
#elif defined(WITH_XENON)
#	define _i5 "\nlibxenon \f[c:#707070]· \f[h:80]https://github.com/Free60Project/libxenon\f[/h]\f[/c]"
#elif defined(WITH_DOS)
#	define _i5 "\nDJGPP \f[c:#707070]· \f[h:80]https://www.delorie.com/djgpp/\f[/h]\f[/c]"
#else
#	define _i5 ""
#endif

// GLEW is an OpenGL extension loader - irrelevant to the non-OpenGL backends
#if defined(WITH_GLEW) && defined(WITH_RHI_GL)
#	define _i6 "\nGLEW \f[c:#707070]· \f[h:80]https://glew.sourceforge.net/\f[/h]\f[/c]"
#else
#	define _i6 ""
#endif

// Audio backend: OpenAL where the platform has one, otherwise the engine's own software mixer over the SDK's
// output path (credited above), named after the hardware/service it feeds
#if defined(WITH_ASND)
#	define _i7 "\nASND audio (software mixer)"
#elif defined(WITH_AICA)
#	define _i7 "\nAICA audio (software mixer)"
#elif defined(WITH_NDSP)
#	define _i7 "\nNDSP audio (software mixer)"
#elif defined(WITH_XENONAUDIO)
#	define _i7 "\nXenon audio (software mixer)"
#elif defined(WITH_N64AUDIO)
#	define _i7 "\nAI audio (software mixer)"
#elif defined(WITH_PS3AUDIO)
#	define _i7 "\nPS3 audio (software mixer)"
#elif defined(WITH_PSPAUDIO)
#	define _i7 "\nsceAudio (software mixer)"
#elif defined(WITH_PS2AUDIO)
#	define _i7 "\naudsrv (software mixer)"
#elif defined(WITH_AHIAUDIO)
#	define _i7 "\nAHI audio (software mixer)"
#elif defined(WITH_SBAUDIO)
#	define _i7 "\nSound Blaster audio (software mixer)"
#elif defined(WITH_SDLAUDIO)
#	define _i7 "\nSDL audio (software mixer)"
#elif defined(WITH_AUDIO)
#	define _i7 "\nOpenAL \f[c:#707070]· \f[h:80]https://github.com/kcat/openal-soft\f[/h]\f[/c]"
#else
#	define _i7 ""
#endif

#if defined(WITH_VORBIS)
#	define _i8 "\nVorbis \f[c:#707070]· \f[h:80]https://github.com/xiph/vorbis\f[/h]\f[/c]"
#else
#	define _i8 ""
#endif

// The two module decoders are alternatives, never both - whichever one was built plays the music
#if defined(WITH_OPENMPT)
#	define _i9 "\nlibopenmpt \f[c:#707070]· \f[h:80]https://lib.openmpt.org/libopenmpt/\f[/h]\f[/c]"
#elif defined(WITH_XMP)
#	define _i9 "\nlibxmp \f[c:#707070]· \f[h:80]https://libxmp.sourceforge.net/\f[/h]\f[/c]"
#else
#	define _i9 ""
#endif

#if defined(WITH_WEBP)
#	define _i10 "\nlibwebp \f[c:#707070]· \f[h:80]https://github.com/webmproject/libwebp\f[/h]\f[/c]"
#else
#	define _i10 ""
#endif

#if defined(WITH_CURL)
#	define _i11 "\nlibcurl \f[c:#707070]· \f[h:80]https://curl.se/libcurl/\f[/h]\f[/c]"
#else
#	define _i11 ""
#endif

#if defined(WITH_ZLIB)
#	define _i12 "\nzlib \f[c:#707070]· \f[h:80]https://www.zlib.net/\f[/h]\f[/c]"
#else
#	define _i12 ""
#endif

#if defined(WITH_IMGUI)
#	define _i13 "\nImGui \f[c:#707070]· \f[h:80]https://github.com/ocornut/imgui\f[/h]\f[/c]"
#else
#	define _i13 ""
#endif

#if defined(WITH_ANGELSCRIPT)
#	define _i14 "\nAngelScript \f[c:#707070]· \f[h:80]https://www.angelcode.com/angelscript/\f[/h]\f[/c]"
#else
#	define _i14 ""
#endif

#if defined(WITH_BACKWARD)
#	define _i15 "\nBackward \f[c:#707070]· \f[h:80]https://github.com/bombela/backward-cpp\f[/h]\f[/c]"
#else
#	define _i15 ""
#endif

#if defined(WITH_ONLINE_MULTIPLAYER)
#	define _i16 "\nENet \f[c:#707070]· \f[h:80]https://github.com/lsalzman/enet\f[/h]\f[/c]"
#else
#	define _i16 ""
#endif

#if defined(WITH_ONLINE_MULTIPLAYER) && defined(WITH_WEBSOCKET) && !defined(DEATH_TARGET_EMSCRIPTEN)
#	define _i17 "\nIXWebSocket \f[c:#707070]· \f[h:80]https://github.com/machinezone/IXWebSocket\f[/h]\f[/c]"
#else
#	define _i17 ""
#endif

#define _i18 "\njsoncpp \f[c:#707070]· \f[h:80]https://github.com/open-source-parsers/jsoncpp\f[/h]\f[/c]\nParallel Hashmap \f[c:#707070]· \f[h:80]https://github.com/greg7mdp/parallel-hashmap\f[/h]\f[/c]\n\f[h:80]Parts of \f[/h]Corrade \f[c:#707070]· \f[h:80]https://github.com/mosra/corrade\f[/h]\f[/c]\nPattern-defeating quicksort \f[c:#707070]· \f[h:80]https://github.com/orlp/pdqsort\f[/h]\f[/c]"

#if defined(WITH_TRACY)
#	define _i19 "\n\n\f[h:86]Tracy integration is enabled.\f[/h]"
#else
#	define _i19 ""
#endif

#define ADDITIONAL_INFO _i1 _i2 _i3 _i4 _i5 _i6 _i7 _i8 _i9 _i10 _i11 _i12 _i13 _i14 _i15 _i16 _i17 _i18 _i19

using namespace Jazz2::UI::Menu::Resources;

namespace Jazz2::UI::Menu
{
	AboutSection::AboutSection()
		: _maxScrollOffset(0.0f), _touchTime(0.0f), _touchSpeed(0.0f), _scrollOffset(0.0f), _scrollRate(0.0f),
			_touchDirection(0), _autoScroll(true), _rewind(false)
	{
		auto& resolver = ContentResolver::Get();

		char text[8192];
		char* textPtr = text;
		std::size_t textSize = sizeof(text);

		// TRANSLATORS: Header text in About section
		auto headerText = _("Reimplementation of the game \f[c:#9e7056]Jazz Jackrabbit 2\f[/c] released in 1998. Supports various versions of the game (Shareware Demo, Holiday Hare '98, The Secret Files and Christmas Chronicles). Also, it partially supports some features of JJ2+ extension.");
		// TRANSLATORS: Link to website under header text in About section
		auto websiteText = _("For more information, visit the official website:");
		// TRANSLATORS: Label in About section
		auto developersText = _("Developers");
		// TRANSLATORS: Label in About section
		auto contributorsText = _("Contributors");
		// TRANSLATORS: Label in About section
		auto translatorsText = _("Translators");
		// TRANSLATORS: Footer text in About section
		auto footerText = _("This project uses modified \f[c:#9e7056]nCine\f[/c] game engine and following libraries:");

		std::size_t length = formatInto({ textPtr, textSize },
			"{}\n{}\n\f[w:80]\f[c:#707070]https://de4th.dev/jazz2/\f[/c]\f[/w]\n\n\n"
			"\f[h:125]\f[j]{}\f[/j]\f[/h]\n\f[c:#d0705d]Dan R.\f[/c]\n\n\n"
			"\f[h:125]\f[j]{}\f[/j]\f[/h]\n\f[c:#707070]\f[w:80]JJ\f[h:86]2\f[/h]\f[/w]⁺\f[w:50] \f[/w]Team\f[/c]\n\f[c:#707070]arkamar\f[/c]  \f[h:86](Gentoo maintainer)\f[/h]\n\f[c:#707070]Bioxxdevil\f[/c]\n\f[c:#707070]Chewi\f[/c]  \f[h:86](Gentoo maintainer)\f[/h]\n\f[c:#707070]JWP\f[/c]  \f[h:86](xtradeb maintainer)\f[/h]\n\f[c:#707070]Kreeblah\f[/c]  \f[h:86](Homebrew maintainer)\f[/h]\n\f[c:#707070]Mwyann\f[/c]\n\f[c:#707070]nat\f[/c]  \f[h:86](NixOS maintainer)\f[/h]\n\f[c:#707070]roox\f[/c]  \f[h:86](OpenSUSE maintainer)\f[/h]\n\f[c:#707070]Schroedingers Cat\f[/c]\n\f[c:#707070]tunip3\f[/c]\n\f[c:#707070]x_Dub_CZ\f[/c]\n\f[c:#707070]Xandu\f[/c]\n\n\n"
			"\f[h:125]\f[j]{}\f[/j]\f[/h]\n",
			headerText, websiteText, developersText, contributorsText, translatorsText);
		textPtr += length;
		textSize -= length;

		// Search user "Content/Translations/", "Content/Translations/" and "Cache/Translations/" for translators
		StringView userContentPath = resolver.GetUserContentPath();
		if (!userContentPath.empty()) {
			for (auto item : fs::Directory(fs::CombinePath(userContentPath, "Translations"_s), fs::EnumerationOptions::SkipDirectories)) {
				AddTranslator(item, textPtr, textSize);
			}
		}

		for (auto item : fs::Directory(fs::CombinePath(resolver.GetContentPath(), "Translations"_s), fs::EnumerationOptions::SkipDirectories)) {
			AddTranslator(item, textPtr, textSize);
		}

		for (auto item : fs::Directory(fs::CombinePath(resolver.GetCachePath(), "Translations"_s), fs::EnumerationOptions::SkipDirectories)) {
			AddTranslator(item, textPtr, textSize);
		}

		length = formatInto({ textPtr, textSize }, "\n\n{}{}", footerText, ADDITIONAL_INFO);
		textPtr += length;
		textSize -= length;

		_textBlock.SetAlignment(Alignment::Center);
		_textBlock.SetScale(0.8f);
		_textBlock.SetMultiline(true);
		_textBlock.SetWrapping(true);
		_textBlock.SetFont(resolver.GetFont(FontType::Small));
		_textBlock.SetText(StringView{text, std::size_t(textPtr - text)});

		_textBlockHeaderOnly.SetAlignment(Alignment::Center);
		_textBlockHeaderOnly.SetScale(0.8f);
		_textBlockHeaderOnly.SetMultiline(true);
		_textBlockHeaderOnly.SetWrapping(true);
		_textBlockHeaderOnly.SetFont(resolver.GetFont(FontType::Small));
		_textBlockHeaderOnly.SetText(headerText);
	}

	Recti AboutSection::GetClipRectangle(const Recti& contentBounds)
	{
		return Recti(contentBounds.X, contentBounds.Y + TopLine - 1, contentBounds.W, contentBounds.H - TopLine - BottomLine + 2);
	}

	void AboutSection::OnUpdate(float timeMult)
	{
		if (_root->ActionHit(PlayerAction::Fire)) {
			// Approximation of scroll offsets, needs to be changed when header is changed
			if (_scrollOffset > 40.0f && _scrollOffset < 400.0f) {
				if (theApplication().OpenUrl("https://de4th.dev/jazz2/"_s)) {
					_root->PlaySfx("MenuSelect"_s, 0.5f);
				}
			}
		} else if (_root->ActionHit(PlayerAction::Menu)) {
			_root->PlaySfx("MenuSelect"_s, 0.5f);
			_root->LeaveSection();
			return;
		} else if (_root->ActionPressed(PlayerAction::Up)) {
			if (_scrollRate < MaxScrollRate) {
				_scrollRate += 0.16f * timeMult;
			}
			_scrollOffset -= _scrollRate * timeMult;
			_autoScroll = false;
		} else if (_root->ActionPressed(PlayerAction::Down)) {
			if (_scrollRate < MaxScrollRate) {
				_scrollRate += 0.16f * timeMult;
			}
			_scrollOffset += _scrollRate * timeMult;
			_autoScroll = false;
		} else {
			_scrollRate = 0.0f;

			if (_autoScroll) {
				_scrollOffset += (_rewind ? (AutoScrollRate * -40.0f) : AutoScrollRate) * timeMult;
			}
		}

		if (_touchSpeed > 0.0f) {
			if (_touchStart == Vector2f::Zero) {
				float scrollOffset = _scrollOffset + (_touchSpeed * (std::int32_t)_touchDirection * TouchKineticDivider * timeMult);
				if (scrollOffset < 0.0f && _touchDirection < 0) {
					scrollOffset = 0.0f;
					_touchDirection = 1;
					_touchSpeed *= TouchKineticDamping;
				} else if (scrollOffset > _maxScrollOffset && _touchDirection > 0) {
					scrollOffset = _maxScrollOffset;
					_touchDirection = -1;
					_touchSpeed *= TouchKineticDamping;
				}
				_scrollOffset = scrollOffset;
			}

			_touchSpeed = std::max(_touchSpeed - TouchKineticFriction * TouchKineticDivider * timeMult, 0.0f);
		}

		_touchTime += timeMult;
	}

	void AboutSection::OnDraw(Canvas* canvas)
	{
		Recti contentBounds = _root->GetContentBounds();
		float centerX = contentBounds.X + contentBounds.W * 0.5f;
		float topLine = contentBounds.Y + TopLine;
		float bottomLine = contentBounds.Y + contentBounds.H - BottomLine;

		_root->DrawMenuFrame(centerX, topLine, bottomLine);
	}

	void AboutSection::OnDrawClipped(Canvas* canvas)
	{
		Recti contentBounds = _root->GetContentBounds();
		float centerX = contentBounds.X + contentBounds.W * 0.5f;
		float topLine = contentBounds.Y + TopLine;
		float bottomLine = contentBounds.Y + contentBounds.H - BottomLine;

		float viewHeight = (bottomLine - topLine);
		float textBlockHeight = _textBlock.GetCachedHeight();
		_maxScrollOffset = textBlockHeight + viewHeight;
		if (_autoScroll && _rewind && _scrollOffset < viewHeight - 16.0f) {
			_scrollOffset = viewHeight - 16.0f;
			_autoScroll = false;
		} else if (_scrollOffset < 0.0f || textBlockHeight <= 0.0f) {
			_scrollOffset = 0.0f;
		} else if (_scrollOffset > _maxScrollOffset) {
			_scrollOffset = _maxScrollOffset;
			if (_autoScroll) {
				_rewind = true;
			}
		}

		// A small panel (the PSP's 480x272) is wide enough to pass the inset threshold below, yet spending
		// 60 px per side on margins would leave the wrapped credits three quarters of a 480 px screen, and
		// at the full text size a line like "Pattern-defeating quicksort · <url>" would then break after a
		// word or two while barely three of them fit the short viewport at once. The inset and the text
		// scale down together there; the threshold is the one the other sections use. Set every frame so a
		// resized window relays out - both blocks keep the same scale, because the header one is what the
		// glow below is positioned from, and SetScale() is a no-op unless the value actually changes.
		bool compactLayout = (_root->GetViewSize().Y < 300);
		float padding = (compactLayout ? 24.0f : (contentBounds.W > 450.0f ? 60.0f : 20.0f));
		float textScale = (compactLayout ? 0.7f : 0.8f);
		_textBlock.SetScale(textScale);
		_textBlockHeaderOnly.SetScale(textScale);

		Vector2f headerSize = _textBlockHeaderOnly.MeasureSize(Vector2f(contentBounds.W - padding * 2.0f, 1000000.0f));
		_root->DrawElement(MenuGlow, 0, centerX, topLine + viewHeight + headerSize.Y + 14.0f + 2.0f - roundf(_scrollOffset),
			IMenuContainer::MainLayer, Alignment::Center, Colorf(1.0f, 1.0f, 1.0f, 0.4f), 10.0f, 5.0f, true, true);

		int32_t charOffset = 0;
		_textBlock.Draw(canvas, Rectf(contentBounds.X + padding, topLine + viewHeight - roundf(_scrollOffset), contentBounds.W - padding * 2.0f, 1000000.0f),
			IMenuContainer::FontLayer, charOffset, 0.7f, 1.0f, 1.0f);

		if (_scrollOffset > viewHeight - 6.0f) {
			_root->DrawElement(MenuGlow, 0, centerX, topLine, 900, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.3f), 30.0f, 5.0f);
		}
		if (_scrollOffset < _maxScrollOffset - viewHeight) {
			_root->DrawElement(MenuGlow, 0, centerX, bottomLine, 900, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.3f), 30.0f, 5.0f);
		}
	}

	void AboutSection::OnTouchEvent(const nCine::TouchEvent& event, Vector2i viewSize)
	{
		switch (event.Type) {
			case TouchEventType::Down: {
				std::int32_t pointerIndex = event.FindPointerIndex(event.ActionId);
				if (pointerIndex != -1) {
					float y = event.Pointers[pointerIndex].Y * (float)viewSize.Y;
					if (y < 80.0f) {
						_root->PlaySfx("MenuSelect"_s, 0.5f);
						_root->LeaveSection();
						return;
					}

					_touchStart = Vector2f(event.Pointers[pointerIndex].X * viewSize.X, y);
					_touchLast = _touchStart;
					_touchTime = 0.0f;
					_autoScroll = false;
				}
				break;
			}
			case TouchEventType::Move: {
				if (_touchStart != Vector2f::Zero) {
					std::int32_t pointerIndex = event.FindPointerIndex(event.ActionId);
					if (pointerIndex != -1) {
						Vector2f touchMove = Vector2f(event.Pointers[pointerIndex].X * viewSize.X, event.Pointers[pointerIndex].Y * viewSize.Y);
						float delta = _touchLast.Y - touchMove.Y;
						if (delta != 0.0f) {
							_scrollOffset += delta;
							if (delta < -0.1f && _touchDirection >= 0) {
								_touchDirection = -1;
								_touchSpeed = 0.0f;
							} else if (delta > 0.1f && _touchDirection <= 0) {
								_touchDirection = 1;
								_touchSpeed = 0.0f;
							}
							_touchSpeed = (0.8f * _touchSpeed) + (0.2f * std::abs(delta) / TouchKineticDivider);
						}
						_touchLast = touchMove;
					}
				}
				break;
			}
			case TouchEventType::Up: {
				bool alreadyMoved = (_touchStart == Vector2f::Zero || (_touchStart - _touchLast).SqrLength() > 100 || _touchTime > FrameTimer::FramesPerSecond);
				_touchStart = Vector2f::Zero;
				if (alreadyMoved) {
					return;
				}

				if (_touchLast.Y > 120.0f) {
					// Approximation of scroll offsets, needs to be changed when header is changed
					if (_scrollOffset > 40.0f && _scrollOffset < 400.0f) {
						if (theApplication().OpenUrl("https://de4th.dev/jazz2/"_s)) {
							_root->PlaySfx("MenuSelect"_s, 0.5f);
						}
					}
				}
				break;
			}
		}
	}

	void AboutSection::AddTranslator(StringView languageFile, char*& result, std::size_t& resultLength)
	{
		if (fs::GetExtension(languageFile) != "mo"_s) {
			return;
		}

		auto language = fs::GetFileNameWithoutExtension(languageFile);
		if (language.empty() || language.size() >= sizeof(PreferencesCache::Language)) {
			return;
		}

		I18n i18n;
		if (!i18n.LoadFromFile(languageFile)) {
			return;
		}

		String desc = i18n.GetTranslationDescription();
		std::size_t descLength = desc.size();
		if (descLength == 0 || descLength >= resultLength) {
			return;
		}

		StringView langName = I18n::GetLanguageName(language);

		std::int32_t lineLength;
		if (langName) {
			lineLength = formatInto({ result, resultLength }, "\f[c:#707070]{}\f[/c]  \f[h:86]({})\f[/h]\n", desc, langName);
		} else {
			lineLength = formatInto({ result, resultLength }, "\f[c:#707070]{}\f[/c]\n", desc);
		}
		result += lineLength;
		resultLength -= lineLength;
	}
}