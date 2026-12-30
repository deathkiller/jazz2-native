#include "GraphicsOptionsSection.h"
#include "RescaleModeSection.h"
#include "SafeAreaOptionsSection.h"
#include "../Font.h"
#include "../../ContentResolver.h"
#include "../../PreferencesCache.h"
#include "../../Rendering/SplitscreenLayout.h"	// WITH_DYNAMIC_SPLITSCREEN (a header macro as well)
#include "../../Rendering/UpscaleRenderPass.h"

#include "../../../nCine/Application.h"
#include "../../../nCine/Base/FrameTimer.h"
#include "../../../nCine/Graphics/RHI/RhiFwd.h"	// RHI_CAP_POSTPROCESSING (a header macro, not a build define)

#include <Core/I18n.h>
#include <Environment.h>
#include <Utf8.h>

#include <algorithm>

#if defined(DEATH_TARGET_ANDROID)
#	include "../../../nCine/Backends/Android/AndroidApplication.h"
#endif

namespace Jazz2::UI::Menu
{
	GraphicsOptionsSection::~GraphicsOptionsSection()
	{
		if (_isDirty) {
			_isDirty = false;
			PreferencesCache::Save();
		}
	}

	void GraphicsOptionsSection::OnShow(IMenuContainer* root)
	{
		MenuSection::OnShow(root);

		if (_content != nullptr) {
			return;
		}

		// TRANSLATORS: Header of Options > Graphics section
		SetTitle(_("Graphics"));

		auto list = std::make_unique<ScrollView>();

#if defined(RHI_CAP_POSTPROCESSING) && !defined(DISABLE_RESCALE_SHADERS)
		// The direct rendering tier has no rescale/antialiasing shader passes (the scene is rendered at the
		// logical resolution directly into the screen framebuffer, see UpscaleRenderPass), so the option is
		// hidden there. `DISABLE_RESCALE_SHADERS` takes the same passes out of a build that does have the
		// tier - the PS Vita's, where the section would list modes that then resolve to no program at all.
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ListItem>(_("Rescale Mode"), [root]() { root->SwitchToSection<RescaleModeSection>(); });
#endif

#if defined(DEATH_TARGET_DOS)
		// The game sets the screen mode itself and renders into it directly, so the screen resolution is the rendering
		// resolution: it's one of the fixed sizes of ScreenResolutionPreset, those the device lists (the ones the card has)
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Screen Resolution"),
			[this]() -> StringView {
				Vector2i res = theApplication().GetGfxDevice().GetDrawableResolution();
				_resolutionValue = format("{}x{}", res.X, res.Y);
				return _resolutionValue;
			},
			[this](std::int32_t direction) {
				auto& gfxDevice = theApplication().GetGfxDevice();
				const IGfxDevice::Monitor& monitor = gfxDevice.GetMonitor();
				const Vector2i current = gfxDevice.GetDrawableResolution();
				auto isAvailable = [&monitor](Vector2i size) {
					for (std::uint32_t i = 0; i < monitor.VideoModeCount; i++) {
						if (std::int32_t(monitor.VideoModes[i].Width) == size.X && std::int32_t(monitor.VideoModes[i].Height) == size.Y) {
							return true;
						}
					}
					return false;
				};

				// Start from the current size (the device may have picked one by the preset), clamped at the ends
				constexpr std::int32_t FirstPreset = std::int32_t(ScreenResolutionPreset::_320x200);
				constexpr std::int32_t PresetEnd = std::int32_t(ScreenResolutionPreset::Count);
				std::int32_t index = (direction > 0 ? FirstPreset - 1 : PresetEnd);
				for (std::int32_t i = FirstPreset; i < PresetEnd; i++) {
					if (PreferencesCache::GetScreenResolutionSize(ScreenResolutionPreset(i)) == current) {
						index = i;
						break;
					}
				}
				ScreenResolutionPreset preset = ScreenResolutionPreset::Unknown;
				for (std::int32_t i = index + direction; i >= FirstPreset && i < PresetEnd; i += direction) {
					if (isAvailable(PreferencesCache::GetScreenResolutionSize(ScreenResolutionPreset(i)))) {
						preset = ScreenResolutionPreset(i);
						break;
					}
				}
				if (preset == ScreenResolutionPreset::Unknown) {
					return;
				}
				const Vector2i size = PreferencesCache::GetScreenResolutionSize(preset);
				PreferencesCache::ScreenResolutionOverride = preset;
				// The viewports follow the new mode at once, the sections lay themselves out again at the next update
				gfxDevice.SetResolution(true, size.X, size.Y);
				_root->ApplyPreferencesChanges(ChangedPreferencesType::Graphics | ChangedPreferencesType::Layout);
				_isDirty = true;
			});
#else
		// Display-only row (no OnChange): shows the current drawable resolution without arrows
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Screen Resolution"),
			[this]() -> StringView {
				Vector2i res = theApplication().GetGfxDevice().GetDrawableResolution();
				_resolutionValue = format("{}x{}", res.X, res.Y);
				return _resolutionValue;
			},
			nullptr);
#endif

#if defined(RHI_CAP_POSTPROCESSING)
		// The most the scene is rendered at - the logical view is bounded by the default size scaled by this
		// (see UpscaleRenderPass::CalculateViewSize), and a smaller display keeps a view of its own size. On PS
		// Vita it sizes the frame surface itself instead (see PreferencesCache::ApplyRenderingResolution), so
		// the whole frame is rendered at that fraction of the panel, the drawable follows and the view follows
		// the drawable. The direct rendering tier renders straight into the screen framebuffer at the display's
		// own (small) size, where there is nothing left to lower, so the option is hidden there.
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Rendering Resolution"),
			[this]() -> StringView {
				// The menu's view is computed by the same rule as the level's, so this is the size the scene will be
				Vector2i viewSize = _root->GetViewSize();
				_renderingResolutionValue = format("{}% ({}x{})", PreferencesCache::RenderingResolutionPercent, viewSize.X, viewSize.Y);
				return _renderingResolutionValue;
			},
			[this](std::int32_t direction) {
				// Ascending presets so Right increases and Left decreases; clamped at the ends (no wraparound)
#if defined(WITH_RHI_GXM)
				// The Vita's frame surface is the panel scaled by this, and 75% (720x408) already covers the
				// logical view - the full panel would only resample that same scene into 960x544 for another
				// full-panel pass, and looks worse for it
				static const std::int32_t presets[] = { 50, 60, 75 };
#else
				// Stepped evenly in fill rate (about 25%, 36%, 56%, 72% and 100% of the unscaled view's
				// pixels), which is what the option is bought with. It stops at 50% because the preference
				// bounds the logical view too, so anything lower also shows that much less of the level
				static const std::int32_t presets[] = { 50, 60, 75, 85, 100 };
#endif
				constexpr std::int32_t count = (std::int32_t)(sizeof(presets) / sizeof(presets[0]));
				std::int32_t index = count - 1;
				for (std::int32_t i = 0; i < count; i++) {
					if (PreferencesCache::RenderingResolutionPercent <= presets[i]) {
						index = i;
						break;
					}
				}
				index += direction;
				if (index < 0) {
					index = 0;
				} else if (index >= count) {
					index = count - 1;
				}
				PreferencesCache::RenderingResolutionPercent = presets[index];
				// The drawable itself changes on PS Vita, so the device goes first and the viewports are laid out
				// for the result; every section in the stack then lays itself out again for the new view size
				// (at the next update, as this widget is what is asking - see MenuContainerBase)
				PreferencesCache::ApplyRenderingResolution();
				_root->ApplyPreferencesChanges(ChangedPreferencesType::Graphics | ChangedPreferencesType::Layout);
				_isDirty = true;
			});
#endif

#if defined(NCINE_HAS_WINDOWS)
#	if defined(DEATH_TARGET_WINDOWS_RT)
		// Xbox is always fullscreen
		if (Environment::CurrentDeviceType != DeviceType::Xbox)
#	endif
		{
			// TRANSLATORS: Menu item in Options > Graphics section
			list->Add<ChoiceItem>(_("Fullscreen"),
				// TRANSLATORS: Option for on/off items in Options > Graphics section
				[]() -> StringView { return (PreferencesCache::EnableFullscreen ? _("Enabled") : _("Disabled")); },
				[this](std::int32_t) {
					PreferencesCache::EnableFullscreen = !PreferencesCache::EnableFullscreen;
					theApplication().GetGfxDevice().SetResolution(PreferencesCache::EnableFullscreen);
					// The cursor follows the policy of the state handler, as when it's toggled by a key (see Main.cpp)
					_root->ApplyCursorPolicy();
					_isDirty = true;
				});
		}
#endif
#if defined(RHI_CAP_POSTPROCESSING) && !defined(DEATH_TARGET_VITA)
		// The antialiasing subpass is part of the rescale shader chain, which the direct tier bypasses
		// entirely, so the option is hidden there too. It is likewise hidden on PS Vita: vitaGL's runtime shader
		// compiler cannot build the antialiasing resolve shader (see ContentResolver / UpscaleRenderPass).
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Antialiasing"),
			// TRANSLATORS: Option for on/off items in Options > Graphics section
			[]() -> StringView { return ((PreferencesCache::ActiveRescaleMode & RescaleMode::UseAntialiasing) == RescaleMode::UseAntialiasing ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) {
				RescaleMode newMode = (PreferencesCache::ActiveRescaleMode & RescaleMode::TypeMask);
				if ((PreferencesCache::ActiveRescaleMode & RescaleMode::UseAntialiasing) != RescaleMode::UseAntialiasing) {
					newMode |= RescaleMode::UseAntialiasing;
				}
				PreferencesCache::ActiveRescaleMode = newMode;
				_root->ApplyPreferencesChanges(ChangedPreferencesType::Graphics);
				_isDirty = true;
			});
#endif
#if defined(RHI_CAP_POSTPROCESSING) && !defined(RHI_LOW_POWER_GPU)
		// The colors of the 16-bit renderer of JJ2+ (see DitheringScope), of the textured and translucent background layers
		// themselves, of everything behind the sprites, or of the whole scene. The direct tier has no pass to do it in (the
		// fixed-function backends and the software renderer compile the dither out), and a low-power GPU can't afford it -
		// measured at a sixth of the frame rate over a full-screen background on the Vita's SGX543, so the option isn't
		// there either, which covers both PS Vita backends and the OpenGL|ES 2.0 profile.
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Dithering"),
			[]() -> StringView {
				switch (PreferencesCache::Dithering) {
					// TRANSLATORS: Option for on/off items in Options > Graphics section
					default: return _("Disabled");
					// TRANSLATORS: Option for Dithering in Options > Graphics section, only the textured and translucent background layers are dithered
					case DitheringScope::Layers: return _("Background Layers");
					// TRANSLATORS: Option for Dithering in Options > Graphics section, everything behind the sprites is dithered
					case DitheringScope::BehindSprites: return _("Behind Sprites");
					// TRANSLATORS: Option for Dithering in Options > Graphics section, the whole scene is dithered
					case DitheringScope::Screen: return _("Whole Screen");
				}
			},
			[this](std::int32_t direction) {
				// Disabled, then each scope wider than the one before, clamped at the ends - a press goes around
				constexpr std::int32_t Count = (std::int32_t)DitheringScope::Screen + 1;
				std::int32_t index = (std::int32_t)PreferencesCache::Dithering;
				index = (direction == 0 ? (index + 1) % Count : std::clamp<std::int32_t>(index + (direction < 0 ? -1 : 1), 0, Count - 1));
				PreferencesCache::Dithering = (DitheringScope)index;
				_root->ApplyPreferencesChanges(ChangedPreferencesType::Graphics);
				_isDirty = true;
			});
#endif
#if defined(RHI_CAP_POSTPROCESSING)
		// Blur effects are not supported by the direct rendering tier. Their chain of off-screen passes is shorter
		// at a lower lighting resolution (see PlayerViewport::Initialize()), which is what the PS Vita defaults to.
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Blur Effects"),
			// TRANSLATORS: Option for on/off items in Options > Graphics section
			[]() -> StringView { return (PreferencesCache::BlurEffects ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) {
				PreferencesCache::BlurEffects = !PreferencesCache::BlurEffects;
				_root->ApplyPreferencesChanges(ChangedPreferencesType::Graphics);
				_isDirty = true;
			});
#endif
#if defined(RHI_CAP_POSTPROCESSING)
		// Sizes the off-screen lighting buffer of the shader lighting path (see PlayerViewport), which the
		// direct tier does not create at all - it composites a CPU lightmap of its own instead
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Lighting Resolution"),
			[this]() -> StringView {
				// The pixel size is the one the buffer will actually have, so it is derived from the CURRENT
				// view size rather than from LevelHandler::DefaultWidth/Height. Those are only the upper bound
				// of the logical view: a display smaller than 720x405 (the PS Vita's 480x272, say) gets a view
				// of its own size instead, and quoting the cap there claims a lighting buffer larger than the
				// whole screen. The menu's view size is computed by the same rule from the same constants as
				// the level's, so it is the same number the level will use
				Vector2i viewSize = _root->GetViewSize();
				_lightingResolutionValue = format("{}% ({}x{})", PreferencesCache::LightingResolutionPercent,
					viewSize.X * PreferencesCache::LightingResolutionPercent / 100,
					viewSize.Y * PreferencesCache::LightingResolutionPercent / 100);
				return _lightingResolutionValue;
			},
			[this](std::int32_t direction) {
				// Ascending presets so Right increases and Left decreases; clamped at the ends (no wraparound)
				static const std::int32_t presets[] = { 12, 25, 50, 75, 100 };
				constexpr std::int32_t count = (std::int32_t)(sizeof(presets) / sizeof(presets[0]));
				std::int32_t index = count - 1;
				for (std::int32_t i = 0; i < count; i++) {
					if (PreferencesCache::LightingResolutionPercent <= presets[i]) {
						index = i;
						break;
					}
				}
				index += direction;
				if (index < 0) {
					index = 0;
				} else if (index >= count) {
					index = count - 1;
				}
				PreferencesCache::LightingResolutionPercent = presets[index];
				_root->ApplyPreferencesChanges(ChangedPreferencesType::Graphics);
				_isDirty = true;
			});
#endif
		// Debris and weather particles (see TileMap::CreateDebris): off, about half of every burst, or all of
		// them. Ultra is reserved for a future tier and not offered yet, so the cycle stops at High and a
		// configuration that carries Ultra reads as High.
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Particle Quality"),
			[]() -> StringView {
				switch (PreferencesCache::Particles) {
					// TRANSLATORS: Option for Particle Quality item in Options > Graphics section, no particles are shown
					case ParticleQuality::Off: return _("Off");
					// TRANSLATORS: Option for Particle Quality item in Options > Graphics section
					case ParticleQuality::Low: return _("Low");
					// TRANSLATORS: Option for Particle Quality item in Options > Graphics section
					default: return _("High");
				}
			},
			[this](std::int32_t direction) {
				std::int32_t index = std::min((std::int32_t)PreferencesCache::Particles, (std::int32_t)ParticleQuality::High) + direction;
				if (index < (std::int32_t)ParticleQuality::Off) {
					index = (std::int32_t)ParticleQuality::Off;
				} else if (index > (std::int32_t)ParticleQuality::High) {
					index = (std::int32_t)ParticleQuality::High;
				}
				PreferencesCache::Particles = (ParticleQuality)index;
				_isDirty = true;
			});
#if defined(RHI_CAP_POSTPROCESSING)
		// Selects between the two Combine shader variants (see LevelHandler), neither of which the direct
		// tier uses - its water is the per-row tint and wave applied by the device's software compositor
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Water Quality"),
			// TRANSLATORS: Option for Water Quality item in Options > Graphics section
			[]() -> StringView { return (PreferencesCache::LowWaterQuality ? _("Low") : _("High")); },
			[this](std::int32_t) {
				PreferencesCache::LowWaterQuality = !PreferencesCache::LowWaterQuality;
				_root->ApplyPreferencesChanges(ChangedPreferencesType::Graphics);
				_isDirty = true;
			});
#endif
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Show Player Trails"),
			// TRANSLATORS: Option for on/off items in Options > Graphics section
			[]() -> StringView { return (PreferencesCache::ShowPlayerTrails ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) {
				PreferencesCache::ShowPlayerTrails = !PreferencesCache::ShowPlayerTrails;
				_isDirty = true;
			});
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		// TRANSLATORS: Menu item in Options > Graphics section, local players who are close to each other share one view, the screen is split only if they are far
		list->Add<ChoiceItem>(_("Dynamic Splitscreen"),
			[]() -> StringView {
				switch (PreferencesCache::DynamicSplitscreen) {
					// TRANSLATORS: Option for on/off items in Options > Graphics section
					default: return _("Disabled");
					// TRANSLATORS: Option for Dynamic Splitscreen item in Options > Graphics section, used only in the cooperation game mode
					case DynamicSplitscreenMode::CooperationOnly: return _("Cooperation Only");
					// TRANSLATORS: Option for Dynamic Splitscreen item in Options > Graphics section, used in all game modes
					case DynamicSplitscreenMode::AllGameModes: return _("All Game Modes");
				}
			},
			[this](std::int32_t direction) {
				constexpr std::int32_t Count = (std::int32_t)DynamicSplitscreenMode::AllGameModes + 1;
				PreferencesCache::DynamicSplitscreen = (DynamicSplitscreenMode)(((std::int32_t)PreferencesCache::DynamicSplitscreen + direction + Count) % Count);
				_root->ApplyPreferencesChanges(ChangedPreferencesType::Graphics);
				_isDirty = true;
			});
		// TRANSLATORS: Menu item in Options > Graphics section, HUD of each player follows their view in Dynamic Splitscreen, otherwise it stays in a corner of the screen
		list->Add<ChoiceItem>(_("Adaptive HUD"),
			// TRANSLATORS: Option for on/off items in Options > Graphics section
			[]() -> StringView { return (PreferencesCache::AdaptiveHud ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) {
				PreferencesCache::AdaptiveHud = !PreferencesCache::AdaptiveHud;
				_isDirty = true;
			});
#endif
#if defined(WITH_MULTIPLAYER)
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Preferred Splitscreen"),
			// TRANSLATORS: Option for Preferred Splitscreen item in Options > Graphics section, the direction the screen is split in
			[]() -> StringView { return (PreferencesCache::PreferVerticalSplitscreen ? _("Vertical") : _("Horizontal")); },
			[this](std::int32_t) {
				PreferencesCache::PreferVerticalSplitscreen = !PreferencesCache::PreferVerticalSplitscreen;
				_root->ApplyPreferencesChanges(ChangedPreferencesType::Graphics);
				_isDirty = true;
			});
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Prefer Zoom Out"),
			// TRANSLATORS: Option for on/off items in Options > Graphics section
			[]() -> StringView { return (PreferencesCache::PreferZoomOut ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) {
				PreferencesCache::PreferZoomOut = !PreferencesCache::PreferZoomOut;
				_root->ApplyPreferencesChanges(ChangedPreferencesType::Graphics);
				_isDirty = true;
			});
#endif
#if !defined(DEATH_TARGET_SWITCH)
		// A display wider than 16:9 is shown more of the level to the sides, or a 16:9 box with bars
		if constexpr (Rendering::UpscaleRenderPass::HasExtendedView) {
#	if defined(DEATH_TARGET_WINDOWS_RT)
			if (Environment::CurrentDeviceType != DeviceType::Xbox)
#	endif
			{
				// TRANSLATORS: Menu item in Options > Graphics section, a display wider than 2:1 shows more of the level to the sides instead of black bars
				list->Add<ChoiceItem>(_("Fill Ultrawide Screen"),
					// TRANSLATORS: Option for on/off items in Options > Graphics section
					[]() -> StringView { return (PreferencesCache::ExtendUltrawideView ? _("Enabled") : _("Disabled")); },
					[this](std::int32_t) {
						PreferencesCache::ExtendUltrawideView = !PreferencesCache::ExtendUltrawideView;
						_root->ApplyPreferencesChanges(ChangedPreferencesType::Graphics);
						_isDirty = true;
					});
			}
		}
#endif
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ListItem>(_("Safe Area"), [root]() { root->SwitchToSection<SafeAreaOptionsSection>(); });
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Keep Aspect Ratio In Cinematics"),
			// TRANSLATORS: Option for on/off items in Options > Graphics section
			[]() -> StringView { return (PreferencesCache::KeepAspectRatioInCinematics ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) {
				PreferencesCache::KeepAspectRatioInCinematics = !PreferencesCache::KeepAspectRatioInCinematics;
				_isDirty = true;
			});
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Unaligned Viewport"),
			// TRANSLATORS: Option for on/off items in Options > Graphics section, keep the color tags \f[c:#d0705d] and \f[/c] as they are
			[]() -> StringView { return (PreferencesCache::UnalignedViewport ? _("Enabled \f[c:#d0705d](Experimental)\f[/c]") : _("Disabled")); },
			[this](std::int32_t) {
				PreferencesCache::UnalignedViewport = !PreferencesCache::UnalignedViewport;
				_isDirty = true;
			});
		// Basic is the frame rate counter (and the round trip time online); Detailed adds where the time of a frame
		// goes, the GPU and what the hardware reports, and the memory (see PerformanceOverlay)
		// TRANSLATORS: Menu item in Options > Graphics section
		list->Add<ChoiceItem>(_("Performance Metrics"),
			[]() -> StringView {
				switch (PreferencesCache::PerformanceMetrics) {
					// TRANSLATORS: Option for Performance Metrics item in Options > Graphics section, nothing is shown
					default: return _("Off");
					// TRANSLATORS: Option for Performance Metrics item in Options > Graphics section, only the frame rate is shown
					case PerformanceMetricsLevel::Basic: return _("Basic");
					// TRANSLATORS: Option for Performance Metrics item in Options > Graphics section, the frame rate and the time each part of a frame takes
					case PerformanceMetricsLevel::Detailed: return _("Detailed");
				}
			},
			[this](std::int32_t direction) {
				// 3 contiguous values (Off/Basic/Detailed); Left/Right step backward/forward with wraparound
				PreferencesCache::PerformanceMetrics = (PerformanceMetricsLevel)(((std::int32_t)PreferencesCache::PerformanceMetrics + direction + 3) % 3);
				PreferencesCache::ApplyPerformanceMetrics();
				_isDirty = true;
			});

		SetContent(Death::move(list));
	}

	void GraphicsOptionsSection::OnHide()
	{
		// The table is not shown while another section covers this one, so it does not keep its texture meanwhile;
		// it is built again the first frame this section is back
		_performanceOverlay.Release();

		WidgetSection::OnHide();
	}

	void GraphicsOptionsSection::OnUpdate(float timeMult)
	{
		// Before the widgets, as activating one of them can leave the section, which destroys it. The table is
		// rebuilt here rather than while drawing because it is rendered into a texture of its own, in a pass that
		// has to be scheduled before the scene is visited.
		if (PreferencesCache::PerformanceMetrics == PerformanceMetricsLevel::Detailed) {
			if (_performanceOverlay.Update()) {
				Vector2i viewSize = _root->GetViewSize();
				Rectf view = PreferencesCache::ApplySafeArea(Rectf(0.0f, 0.0f, (float)viewSize.X, (float)viewSize.Y), viewSize);
				_performanceOverlay.Build(ContentResolver::Get().GetFont(FontType::Small), view.H * 0.6f);
			}
		} else {
			_performanceOverlay.Release();
		}

		WidgetSection::OnUpdate(timeMult);
	}

	void GraphicsOptionsSection::OnDraw(Canvas* canvas)
	{
		WidgetSection::OnDraw(canvas);

		// Performance Metrics (FPS counter overlay drawn outside the framed content area), shown here too so the
		// effect of the options above can be watched while they are changed. It sits in the top corner, which is
		// exactly where a display that crops its edges would swallow it, so it is placed against the safe area
		// rather than against the view - as its counterpart in the HUD is.
		if (PreferencesCache::PerformanceMetrics != PerformanceMetricsLevel::Off) {
			Vector2i viewSize = canvas->ViewSize;
			Rectf view = PreferencesCache::ApplySafeArea(Rectf(0.0f, 0.0f, (float)viewSize.X, (float)viewSize.Y), viewSize);
			// Not in the bars at the sides of the view
			Recti visible = _root->GetVisibleBounds();
			view.Intersect(Rectf((float)visible.X, (float)visible.Y, (float)visible.W, (float)visible.H));
			float metricsRight = view.X + view.W - 4.0f;
			float metricsTop = view.Y + 1.0f;
#if defined(DEATH_TARGET_ANDROID)
			if (static_cast<AndroidApplication&>(theApplication()).IsScreenRound()) {
				metricsRight = view.X + view.W / 2 + 40.0f;
				metricsTop = view.Y + 6.0f;
			}
#endif
			std::int32_t charOffset = 0;
			char stringBuffer[32];
			i32tos((std::int32_t)std::round(theApplication().GetFrameTimer().GetAverageFps()), stringBuffer);
			_root->DrawStringShadow(stringBuffer, charOffset, metricsRight, metricsTop, IMenuContainer::FontLayer,
				Alignment::TopRight, Font::DefaultColor, 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.96f);

			if (PreferencesCache::PerformanceMetrics == PerformanceMetricsLevel::Detailed) {
				// Above the menu's own text, the table covers only the corner it sits in
				_performanceOverlay.Draw(canvas, metricsRight, metricsTop + 16.0f, IMenuContainer::FontLayer + 10);
			}
		}
	}
}
