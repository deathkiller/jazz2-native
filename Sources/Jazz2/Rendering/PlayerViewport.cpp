#include "PlayerViewport.h"
#include "../ContentResolver.h"
#include "../PreferencesCache.h"
#include "../Actors/Player.h"
#include "../UI/HUD.h"

#include "../../nCine/tracy.h"
#include "../../nCine/Base/Random.h"
#include "../../nCine/Graphics/RenderQueue.h"

#include <algorithm>
#include <cmath>

namespace Jazz2::Rendering
{
	namespace
	{
		// How deep under the water it starts to get darker with Formats::LevelSettingsChunk::WaterLighting::Depth, and the distance
		// it takes from there to be completely dark, approximated from what was measured in JJ2+
		constexpr float WaterLightingStartDepth = 512.0f;
		constexpr float WaterLightingDepth = 2048.0f;

		// One axis of the original's camera lead, written for any number of ticks; with one tick it is exactly
		// `step = (step + dir * limit) / 2`, capped at half the remaining gap
		void StepLegacyLead(float& lead, float& step, float target, float limit, float ticks, float keep)
		{
			if (ticks <= 0.0f) {
				return;
			}
			float gap = target - lead;
			float dir = (gap < 0.0f ? -1.0f : 1.0f);
			step = dir * limit + (step - dir * limit) * keep;
			float delta = step * ticks;
			float maxDelta = std::abs(gap) * (1.0f - keep);
			if (delta * dir > maxDelta) {
				delta = gap * (1.0f - keep);
				step = delta / ticks;
			}
			lead += delta;
		}
	}

	PlayerViewport::PlayerViewport(LevelHandler* levelHandler, Actors::ActorBase* targetActor)
		: _levelHandler(levelHandler), _targetActor(targetActor),
#if defined(RHI_CAP_POSTPROCESSING)
			_downsamplePass(this), _blurPass1(this), _blurPass2(this), _blurPass3(this), _blurPass4(this),
#endif
#if defined(TILEMAP_LAYER_EFFECTS)
			_behindCopyPass(this), _behindDownsamplePass(this), _behindBlurPass1(this), _behindBlurPass2(this),
#endif
#if defined(RHI_CAP_POSTPROCESSING)
			_waterCopyPass(this), _waterCopyPasses(0),
#endif
			_cameraViewCenterY(0.0f), _lookAheadDirectionX(1.0f), _lookAheadTurnTime(0.0f), _legacyCameraSpeed(0.0f),
			_legacyCameraDrop(0.0f), _legacyCameraDirection(0), _legacyLookOffset(0.0f), _legacyQuakeTicks(0.0f),
			_legacyQuakeOffset(Vector2f::Zero), _legacyQuakeShown(Vector2f::Zero), _legacyQuakeAccum(1.0f), _centerOnTargetProgress(0.0f),
			_shakeDuration(0.0f), _cameraEaseProgress(1.0f), _cameraScale(1.0f), _zoomFrom(1.0f), _zoomProgress(1.0f), _zoomHeld(false),
			_freeCamera(false), _isObserverCamera(false), _cameraFixedX(false), _cameraFixedY(false)
#if defined(WITH_DYNAMIC_SPLITSCREEN)
			, _isInCell(false), _isCellShown(false), _cellZoom(1.0f), _cellAmbientLight(1.0f)
#endif
	{
		_ambientLight = levelHandler->_defaultAmbientLight;
		_ambientLightTarget = _ambientLight.W;
	}

	bool PlayerViewport::Initialize(SceneNode* sceneNode, SceneNode* outputNode, Recti bounds, Vector2i viewSize, bool isInCell)
	{
		bool notInitialized = (_view == nullptr);

		std::int32_t w = viewSize.X;
		std::int32_t h = viewSize.Y;

		if (notInitialized) {
#if !defined(RHI_CAP_POSTPROCESSING)
			// Direct tier (no shaders or no framebuffers): the scene is rasterized straight into the screen
			// buffer via a textureless viewport (no intermediate FBO); the combine and rescale shader passes
			// are skipped downstream. The viewport rect keeps the on-screen position so splitscreen players
			// land in their own region (on the shader tier the position comes from the CombineRenderer quad
			// instead), and the scissor clips sprites overhanging the region into a neighbouring player's view
			_view = std::make_unique<Viewport>();
			_view->SetViewportRect(bounds);
			_view->SetScissorRect(bounds);
			// The device clear of a screen pass covers the whole screen, which would wipe the other
			// players' already-drawn regions in splitscreen; the screen buffer is cleared once per frame
			// by the backend instead
			_view->SetClearMode(Viewport::ClearMode::Never);
#else
			_viewTexture = std::make_unique<Texture>(nullptr, Texture::ColorTargetFormat, w, h);
			_view = std::make_unique<Viewport>(_viewTexture.get(), Viewport::DepthStencilFormat::None);
#endif

			_camera = std::make_unique<Camera>();

			_view->SetCamera(_camera.get());
			_view->SetRootNode(sceneNode);
		} else {
#if !defined(RHI_CAP_POSTPROCESSING)
			_view->SetViewportRect(bounds);
			_view->SetScissorRect(bounds);
#else
			_view->RemoveAllTextures();
			_viewTexture->Init(nullptr, Texture::ColorTargetFormat, w, h);
			_view->SetTexture(_viewTexture.get());
#endif
		}

		// Y down like the screen - every pass, a render target's included, is top-down (see RhiFwd.h)
		_camera->SetOrthoProjection(0.0f, (float)w, 0.0f, (float)h);

#if defined(RHI_CAP_POSTPROCESSING)
		_viewTexture->SetMagFiltering(SamplerFilter::Nearest);
		_viewTexture->SetWrap(SamplerWrapping::ClampToEdge);
		// Drawn into and read every frame by each player, so worth fast memory where the backend has it
		_viewTexture->SetPreferFastMemory(true);

#if defined(RHI_GL_PROFILE_ES2) || defined(DEATH_TARGET_EMSCRIPTEN)
		// OpenGL|ES 2.0 cannot render into a two-channel texture (GL_RG8 is ES 3.0 and the profile's RG8
		// substitute LUMINANCE_ALPHA is not color-renderable), so the lighting buffer is a full RGBA target
		// there - the lighting shader writes all four channels and Combine only reads .r/.g either way.
		// WebGL 2.0 substitutes RG8 the same way and for the same reason (it has no texture swizzle, see
		// GLTextureFormat::Resolve()), so it inherits the substitution here as well
		constexpr Texture::Format LightingBufferFormat = Texture::Format::RGBA8;
#else
		constexpr Texture::Format LightingBufferFormat = Texture::Format::RG8;
#endif
		if (notInitialized) {
			_lightingRenderer = std::make_unique<LightingRenderer>(this);
			_lightingBuffer = std::make_unique<Texture>(nullptr, LightingBufferFormat,
				w * PreferencesCache::LightingResolutionPercent / 100, h * PreferencesCache::LightingResolutionPercent / 100);
			_lightingView = std::make_unique<Viewport>(_lightingBuffer.get(), Viewport::DepthStencilFormat::None);
			_lightingView->SetRootNode(_lightingRenderer.get());
			_lightingView->SetCamera(_camera.get());
		} else {
			_lightingView->RemoveAllTextures();
			_lightingBuffer->Init(nullptr, LightingBufferFormat,
				w * PreferencesCache::LightingResolutionPercent / 100, h * PreferencesCache::LightingResolutionPercent / 100);
			_lightingView->SetTexture(_lightingBuffer.get());
		}

		_lightingBuffer->SetMagFiltering(SamplerFilter::Nearest);
		_lightingBuffer->SetWrap(SamplerWrapping::ClampToEdge);

		if (PreferencesCache::BlurEffects) {
			// The blur targets are sized to the displayed (logical) viewport size rather than the (possibly
			// supersampled) texture size, so the blur strength - and the in-game bloom - stay consistent in splitscreen
			// zoom-out. Otherwise the larger per-player texture makes the blur cover a smaller fraction of the view
			//
			// The half-size level is what a lighting buffer at 50% already is, and below full lighting resolution the
			// chain is shortened, because every pass is a whole off-screen scene - and on the PS Vita a scene the
			// backend waits out before the next one may sample it, so the pass count costs more than their pixels:
			//  - Below 100% the first blur pass reads the view directly instead of a downsampled copy of it, its
			//    bilinear taps averaging the texels they land between. That covers one halving, and one is all that
			//    is needed - except in zoom-out, where the view texture is twice the size and has to be halved twice.
			//  - At 25% and below, where the lighting buffer is no finer than the quarter-size level itself, that
			//    level is dropped as well and the half-size one stands in for it (see CombineRenderer::OnDraw()).
			const bool downsampleFirst = (w > bounds.W || PreferencesCache::LightingResolutionPercent >= 100);
			const bool quarterLevel = (PreferencesCache::LightingResolutionPercent > 25);
			if (downsampleFirst) {
				_downsamplePass.Initialize(_viewTexture.get(), w / 2, h / 2, Vector2f(0.0f, 0.0f));
			} else {
				_downsamplePass.Dispose();
			}
			_blurPass1.Initialize(downsampleFirst ? _downsamplePass.GetTarget() : _viewTexture.get(),
				bounds.W / 2, bounds.H / 2, Vector2f(1.0f, 0.0f));
			_blurPass2.Initialize(_blurPass1.GetTarget(), bounds.W / 2, bounds.H / 2, Vector2f(0.0f, 1.0f));
			if (quarterLevel) {
				_blurPass3.Initialize(_blurPass2.GetTarget(), bounds.W / 4, bounds.H / 4, Vector2f(1.0f, 0.0f));
				_blurPass4.Initialize(_blurPass3.GetTarget(), bounds.W / 4, bounds.H / 4, Vector2f(0.0f, 1.0f));
			} else {
				_blurPass3.Dispose();
				_blurPass4.Dispose();
			}
		} else {
			_downsamplePass.Dispose();
			_blurPass1.Dispose();
			_blurPass2.Dispose();
			_blurPass3.Dispose();
			_blurPass4.Dispose();
		}
#endif
#if defined(TILEMAP_LAYER_EFFECTS)
		InitializeLayerEffects(w, h);
#endif
#if defined(RHI_CAP_POSTPROCESSING)
		if (_levelHandler->MayDrawWaterInScene() && _levelHandler->_waterShader != nullptr) {
			// Read 1:1 at the pixel the water is drawn at, nearest as the scene itself is by the combine pass
			_waterCopyPass.InitializeCopy(_viewTexture.get(), w, h);
			_waterCopyPass.GetTarget()->SetMagFiltering(SamplerFilter::Nearest);
		} else {
			_waterCopyPass.Dispose();
		}
#endif
		// On the direct tier no lighting render target exists at all: lighting is composited on the CPU by
		// CombineRenderer (the former inert _lightingView stub is gone)

		if (notInitialized) {
			_combineRenderer = std::make_unique<CombineRenderer>(this);
		}
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		_isInCell = isInCell;
		_cellBounds = bounds;
		const bool isRescaled = _levelHandler->_rescalesViews;
		if (isInCell || isRescaled) {
			// Combined into a texture of the same size, so all of the passes stay the same whatever the cell is
			_combineRenderer->SetParent(nullptr);
			_combineRenderer->Initialize(0, 0, w, h);

			if (_outputView == nullptr) {
				_outputBuffer = std::make_unique<Texture>(nullptr, Texture::ColorTargetFormat, w, h);
				_outputCamera = std::make_unique<Camera>();
				_outputView = std::make_unique<Viewport>(_outputBuffer.get(), Viewport::DepthStencilFormat::None);
				_outputView->SetRootNode(_combineRenderer.get());
				_outputView->SetCamera(_outputCamera.get());
				_outputView->SetClearMode(Viewport::ClearMode::Never);
			} else {
				_outputView->RemoveAllTextures();
				_outputBuffer->Init(nullptr, Texture::ColorTargetFormat, w, h);
				_outputView->SetTexture(_outputBuffer.get());
			}
			_outputCamera->SetOrthoProjection(0.0f, (float)w, 0.0f, (float)h);
			_outputCamera->SetView(0.0f, 0.0f, 0.0f, 1.0f);
			_outputBuffer->SetMinFiltering(SamplerFilter::Nearest);
			_outputBuffer->SetMagFiltering(SamplerFilter::Nearest);
			_outputBuffer->SetWrap(SamplerWrapping::ClampToEdge);

			if (!isRescaled) {
				_rescalePass = nullptr;
				return notInitialized;
			}
			if (_rescalePass == nullptr) {
				_rescalePass = std::make_unique<ViewRescalePass>();
			}
			if (isInCell) {
				// In the pixels of the scene, so the cell only copies it
				const Vector2f scale = _levelHandler->_upscalePass.GetTargetTexture()->GetSize().As<float>() / _levelHandler->_sceneSize.As<float>();
				const Vector2i pixelSize = Vector2i(std::max<std::int32_t>((std::int32_t)std::round(bounds.W * scale.X), 1), std::max<std::int32_t>((std::int32_t)std::round(bounds.H * scale.Y), 1));
				_rescalePass->SetParent(nullptr);
				_rescalePass->Initialize(_outputBuffer.get(), bounds.GetSize(), pixelSize);
				UpdateRescaledCell(Rectf(0.0f, 0.0f, 1.0f, 1.0f));
			} else {
				_rescalePass->SetParent(outputNode);
				_rescalePass->Initialize(_outputBuffer.get());
				_rescalePass->SetDestination(bounds.As<float>());
			}
			return notInitialized;
		}

		_rescalePass = nullptr;
		_outputView = nullptr;
		_outputCamera = nullptr;
		_outputBuffer = nullptr;
#endif
		_combineRenderer->SetParent(outputNode);
		_combineRenderer->Initialize(bounds.X, bounds.Y, bounds.W, bounds.H);

		return notInitialized;
	}

	void PlayerViewport::Register()
	{
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		// Drawn as the last ones, in the opposite order
		if (_rescalePass != nullptr) {
			_rescalePass->Register();
		}
		if (_outputView != nullptr) {
			Viewport::GetChain().push_back(_outputView.get());
		}
#endif
#if defined(RHI_CAP_POSTPROCESSING)
		if (PreferencesCache::BlurEffects) {
			// A pass the chain was shortened by (see Initialize()) is disposed and registers nothing
			_blurPass4.Register();
			_blurPass3.Register();
			_blurPass2.Register();
			_blurPass1.Register();
			_downsamplePass.Register();
		}
#endif

#if defined(RHI_CAP_POSTPROCESSING)
		// The water copy goes first, a layer effect in front of the water samples the scene with the water in it
		_view->RemoveSplitPasses();
		_waterCopyPasses = 0;
		if (_waterCopyPass.GetView() != nullptr) {
			_waterCopyPass.Register();
			_waterCopyPasses = _view->AddSplitPass(_waterCopyPass.GetView());
		}
#endif
#if defined(TILEMAP_LAYER_EFFECTS)
		// The passes that blur what is behind the blur layers are drawn by the scene view itself, in the middle of its
		// queue, so they are only in the chain to be visited and committed with the rest
		_layerEffects.CopyPasses = 0;
		_layerEffects.BlurPasses = 0;
		if (_layerEffects.BehindBlur != nullptr || _layerEffects.BehindCopy != nullptr) {
			for (BlurRenderPass* pass : { &_behindCopyPass, &_behindDownsamplePass, &_behindBlurPass1, &_behindBlurPass2 }) {
				if (pass->GetView() != nullptr) {
					pass->Register();
					std::uint32_t bit = _view->AddSplitPass(pass->GetView());
					// A layer asks only for the passes of what it samples
					(pass == &_behindCopyPass ? _layerEffects.CopyPasses : _layerEffects.BlurPasses) |= bit;
				}
			}
		}
#endif

		auto& chain = Viewport::GetChain();
#if !defined(RHI_CAP_POSTPROCESSING)
		// Direct tier: only the scene view exists (no lighting render target; the CPU lightmap composite
		// runs inside the draw phase instead), rendering straight into the screen buffer
		chain.push_back(_view.get());
#else
		chain.push_back(_lightingView.get());
		chain.push_back(_view.get());
#endif
#if defined(TILEMAP_LAYER_EFFECTS)
		// Registered after the scene, so it's drawn before it - the x-ray layers sample it
		if (_xrayMaskView != nullptr) {
			chain.push_back(_xrayMaskView.get());
		}
#endif
	}

	Rectf PlayerViewport::GetBounds() const
	{
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (_outputView != nullptr) {
			return Rectf((float)_cellBounds.X, (float)_cellBounds.Y, (float)_cellBounds.W, (float)_cellBounds.H);
		}
#endif
		// Scripts ask already while the level is loaded, before the viewport is initialized
		return (_combineRenderer != nullptr ? _combineRenderer->GetBounds() : Rectf());
	}

	Rectf PlayerViewport::GetHudBounds() const
	{
		return _hudBounds;
	}

	Rectf PlayerViewport::GetHudArea() const
	{
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (_isInCell) {
			return _cellHudArea;
		}
#endif
		return _hudBounds;
	}

	Vector2i PlayerViewport::GetUnzoomedViewSize() const
	{
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (_isInCell) {
			return _cellBounds.GetSize();
		}
#endif
		return GetViewportSize();
	}

	Rectf PlayerViewport::GetVisibleArea() const
	{
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (_isInCell) {
			return _cellArea;
		}
#endif
		const Vector2f size = GetGameViewSize();
		return Rectf(_cameraPos.X - size.X * 0.5f, _cameraPos.Y - size.Y * 0.5f, size.X, size.Y);
	}

	Vector4f PlayerViewport::GetShownAmbientLight() const
	{
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (_isInCell) {
			return Vector4f(_ambientLight.X, _ambientLight.Y, _ambientLight.Z, _cellAmbientLight);
		}
#endif
		return _ambientLight;
	}

#if defined(WITH_DYNAMIC_SPLITSCREEN)
	void PlayerViewport::PlaceCellCamera(Vector2f cameraPos, Vector2f shakeOffset)
	{
		_cameraPos = cameraPos + shakeOffset;
		if (!PreferencesCache::UnalignedViewport) {
			_cameraPos = Vector2f(floorFast(_cameraPos.X), floorFast(_cameraPos.Y));
		}
		ApplyCameraView();
	}

	const Texture* PlayerViewport::GetCellImage(bool& isRescaled) const
	{
		isRescaled = (_rescalePass != nullptr);
		return (isRescaled ? _rescalePass->GetTarget() : _outputBuffer.get());
	}

	void PlayerViewport::UpdateRescaledCell(const Rectf& visiblePart)
	{
		if (_rescalePass != nullptr) {
			// All of what is rendered in the zoom of the cells, most of it can be outside
			const Vector2f size = _cellBounds.GetSize().As<float>();
			const Vector2f imageSize = _outputBuffer->GetSize().As<float>() / _cellZoom;
			_rescalePass->SetDestination(Rectf((size.X - imageSize.X) * 0.5f, (size.Y - imageSize.Y) * 0.5f, imageSize.X, imageSize.Y));
			_rescalePass->SetVisiblePart(visiblePart);
		}
	}

	Vector2f PlayerViewport::WorldToHud(Vector2f worldPos) const
	{
		const Vector2f shownSize = GetUnzoomedViewSize().As<float>() * _cellZoom;
		return _hudBounds.Center() + (worldPos - _cameraPos) * _hudBounds.GetSize() / shownSize;
	}
#endif

	Vector2i PlayerViewport::GetViewportSize() const
	{
		// A restored level limits the view already while it's loaded, before the viewport is initialized
#if !defined(RHI_CAP_POSTPROCESSING)
		if (_view == nullptr) {
			return Vector2i();
		}
		Recti viewportRect = _view->GetViewportRect();
		return Vector2i(viewportRect.W, viewportRect.H);
#else
		return (_viewTexture != nullptr ? _viewTexture->GetSize() : Vector2i());
#endif
	}

#if defined(RHI_CAP_POSTPROCESSING)
	Texture* PlayerViewport::GetBlurredTarget() const
	{
		// The quarter-size level does not exist at a low lighting resolution (see Initialize()), and the half-size
		// one takes its place. With blur effects disabled neither exists.
		Texture* blurQuarter = _blurPass4.GetTarget();
		return (blurQuarter != nullptr ? blurQuarter : _blurPass2.GetTarget());
	}
#endif

#if defined(TILEMAP_LAYER_EFFECTS)
	void PlayerViewport::InitializeLayerEffects(std::int32_t width, std::int32_t height)
	{
		// Only what the level asks for, so a level without the special layers has no extra pass at all
		Tiles::TileMap* tileMap = _levelHandler->_tileMap.get();
		bool needsMask = (tileMap != nullptr && tileMap->HasXRayLayers());
		const bool hasBlurLayers = (tileMap != nullptr && tileMap->HasBlurBehindLayers());
		// Blurring what is behind a layer follows the blur effects option, a reflection or displacement of it is always
		// shown - a blur layer with neither isn't drawn at all. A reflection layer mirrors the same sharp copy, and a chroma
		// key layer compares its colors with the key.
		bool needsBehindBlur = (hasBlurLayers && PreferencesCache::BlurEffects);
		// What is behind the sprite layer is dithered as one image from such a copy too
		bool needsBehindCopy = ((hasBlurLayers && tileMap->BlurBehindLayersNeedSharpCopy()) ||
			(tileMap != nullptr && (tileMap->HasReflectionLayers() || tileMap->HasChromaKeyLayers())) ||
			(tileMap != nullptr && PreferencesCache::Dithering == DitheringScope::BehindSprites));
		if ((needsMask || needsBehindBlur || needsBehindCopy) && !ContentResolver::Get().CompileLayerEffectShaders()) {
			LOGW("Shaders of the special tile layers are not available, the layers are drawn without their effects");
			needsMask = false;
			needsBehindBlur = false;
			needsBehindCopy = false;
		}

		_layerEffects.View = _view.get();
		_layerEffects.XRayMask = nullptr;
		_layerEffects.XRayDepth = 0;

		if (needsMask) {
			// The format of the lighting buffer, which every backend of this tier is known to render into (OpenGL|ES 2.0
			// cannot render into fewer than four channels). Only the red channel is read.
#	if defined(RHI_GL_PROFILE_ES2) || defined(DEATH_TARGET_EMSCRIPTEN)
			constexpr Texture::Format MaskFormat = Texture::Format::RGBA8;
#	else
			constexpr Texture::Format MaskFormat = Texture::Format::RG8;
#	endif
			// The size of the scene target, so a fragment of the scene finds its own texel in the mask
			if (_xrayMaskView == nullptr) {
				_xrayMaskRenderer = std::make_unique<XRayMaskRenderer>(this);
				_xrayMaskBuffer = std::make_unique<Texture>(nullptr, MaskFormat, width, height);
				_xrayMaskView = std::make_unique<Viewport>(_xrayMaskBuffer.get(), Viewport::DepthStencilFormat::None);
				_xrayMaskView->SetRootNode(_xrayMaskRenderer.get());
				_xrayMaskView->SetClearColor(0.0f, 0.0f, 0.0f, 0.0f);
			} else {
				_xrayMaskView->RemoveAllTextures();
				_xrayMaskBuffer->Init(nullptr, MaskFormat, width, height);
				_xrayMaskView->SetTexture(_xrayMaskBuffer.get());
			}
			_xrayMaskView->SetCamera(_camera.get());
			_xrayMaskBuffer->SetMagFiltering(SamplerFilter::Nearest);
			_xrayMaskBuffer->SetMinFiltering(SamplerFilter::Nearest);
			_xrayMaskBuffer->SetWrap(SamplerWrapping::ClampToEdge);
		} else {
			_xrayMaskView = nullptr;
			_xrayMaskBuffer = nullptr;
			_xrayMaskRenderer = nullptr;
		}

		if (needsBehindBlur) {
			// A blur of its own rather than the bloom chain: that one is rendered from the whole scene, this one only
			// from what is below the layer. Every step is at most a halving, as in the bloom chain (see Initialize()).
#	if defined(RHI_LOW_POWER_GPU)
			// Where every pass is a whole scene of its own (see Initialize()), the first blur reads the view directly
			// and the chain stays at half size
			_behindDownsamplePass.Dispose();
			_behindBlurPass1.Initialize(_viewTexture.get(), width / 2, height / 2, Vector2f(1.0f, 0.0f));
			_behindBlurPass2.Initialize(_behindBlurPass1.GetTarget(), width / 2, height / 2, Vector2f(0.0f, 1.0f));
#	else
			_behindDownsamplePass.Initialize(_viewTexture.get(), width / 2, height / 2, Vector2f(0.0f, 0.0f));
			_behindBlurPass1.Initialize(_behindDownsamplePass.GetTarget(), width / 4, height / 4, Vector2f(1.0f, 0.0f));
			_behindBlurPass2.Initialize(_behindBlurPass1.GetTarget(), width / 4, height / 4, Vector2f(0.0f, 1.0f));
#	endif
			_layerEffects.BehindBlur = _behindBlurPass2.GetTarget();
		} else {
			_behindDownsamplePass.Dispose();
			_behindBlurPass1.Dispose();
			_behindBlurPass2.Dispose();
			_layerEffects.BehindBlur = nullptr;
		}

		if (needsBehindCopy) {
			// A sharp copy of what is behind the layer for the reflections to mirror and the displacement to move, taken
			// first in the middle of the scene (see Register()). A plain copy rather than a downsampling pass of the same
			// size, which would blur it.
#	if defined(RHI_LOW_POWER_GPU)
			// Half the pixels to write and read where every pass costs a whole scene
			_behindCopyPass.InitializeCopy(_viewTexture.get(), width / 2, height / 2);
#	else
			_behindCopyPass.InitializeCopy(_viewTexture.get(), width, height);
#	endif
			_layerEffects.BehindCopy = _behindCopyPass.GetTarget();
		} else {
			_behindCopyPass.Dispose();
			_layerEffects.BehindCopy = nullptr;
		}

		LOGD("Special tile layers: x-ray mask {}, behind blur {}, behind copy {}", needsMask ? "allocated" : "not needed",
			needsBehindBlur ? "allocated" : "not needed", needsBehindCopy ? "allocated" : "not needed");
	}
#endif

	Actors::ActorBase* PlayerViewport::GetTargetActor() const
	{
		return _targetActor;
	}

	PlayerViewport::WaterView PlayerViewport::GetWaterView() const
	{
		WaterView water;
		water.ViewSize = GetWaterViewSize();
		water.Level = GetViewWaterLevel();
		water.Time = _levelHandler->_elapsedFrames * 0.0018f;
		water.CameraPos = _cameraPos * _cameraScale;

		// Wrapped into their periods in double precision, the camera and the time grow without bound
		const auto frac = [](double value) {
			return float(value - std::floor(value));
		};
		constexpr double InvTau = 0.15915494309189535;
		const double cx = double(water.CameraPos.X) / water.ViewSize.X;
		const double cy = double(water.CameraPos.Y) / water.ViewSize.Y;
		const double t = double(water.Time);
		water.WavePhase = Vector4f(frac((cx - t) * 60.0 * InvTau + 0.25), frac((cx - 2.0 * t) * 20.0 * InvTau + 0.25),
			frac((cx + 2.0 * t) * 35.0 * InvTau), frac((cx + 4.0 * t) * 70.0 * InvTau + 0.25));
		const double displacement = std::fmod(t * 0.4, 2.0);
		water.Base = Vector4f(frac(cx * 0.1 + displacement), frac(cy * 0.1 + displacement),
			frac((t * 16.0 + cy * 20.0) * InvTau), frac((t * 5.0 + cy) * 0.125));
		water.RaysBase = frac((cx * 6.0 + cy * 0.5 - 5.0) * 0.125);
		return water;
	}

	Vector2f PlayerViewport::GetWaterViewSize() const
	{
		// Not of the bounds, which are half of them in splitscreen zoom-out
		const Vector2i viewSize = GetViewportSize();
		return Vector2f(std::max((float)viewSize.X, 1.0f), std::max((float)viewSize.Y, 1.0f));
	}

	float PlayerViewport::GetViewWaterLevel() const
	{
		return (_levelHandler->_waterLevel - _cameraPos.Y) * _cameraScale + GetWaterViewSize().Y * 0.5f;
	}

	bool PlayerViewport::IsWaterInScene() const
	{
		if (_levelHandler->GetWaterDepth() == 0) {
			return false;
		}
		if (GetViewWaterLevel() >= GetWaterViewSize().Y) {
			// Nothing of the view is under the water
			return false;
		}
#if defined(RHI_CAP_POSTPROCESSING)
		return (_waterCopyPasses != 0);
#else
		return true;
#endif
	}

	bool PlayerViewport::HasWaterPasses() const
	{
#if defined(RHI_CAP_POSTPROCESSING)
		return (_levelHandler->_waterShader == nullptr || _waterCopyPass.GetView() != nullptr);
#else
		return true;
#endif
	}

	void PlayerViewport::DrawWater(RenderQueue& renderQueue)
	{
		if (!IsWaterInScene()) {
			return;
		}

		auto& material = _waterCommand.GetMaterial();
		if (material.SetShader(_levelHandler->_waterShader)) {
			// Blended to keep its place among the commands of its depth, it's opaque
			material.SetBlendingEnabled(true);
			material.SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);
			material.ReserveUniformsDataMemory();
			_waterCommand.SetType(RenderCommand::Type::TileMap);
			_waterCommand.GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
			if (auto* uniform = material.Uniform(Material::TextureUniformName)) {
				uniform->SetIntValue(0);
			}
			if (auto* uniform = material.Uniform("uTextureNoise")) {
				uniform->SetIntValue(1);
			}
		}

		const WaterView water = GetWaterView();
		const Vector2f& viewSize = water.ViewSize;
		const Rectf cullingRect = _view->GetCullingRect();
		const float invScale = 1.0f / _cameraScale;

#if defined(RHI_CAP_POSTPROCESSING)
		// From just above the crests down, the copy also covers the rows the surface reflects
		const float waveMax = 0.0092f * viewSize.Y;
		const float top = std::clamp(water.Level - waveMax - 4.0f, 0.0f, viewSize.Y);
		const float copyTop = std::clamp((water.Level > 0.0f ? water.Level * 0.97f : water.Level) - waveMax - 0.005f * viewSize.Y - 6.0f, 0.0f, viewSize.Y);
		const Vector2i targetSize = _viewTexture->GetSize();
		const std::int32_t copyTopTexel = std::clamp<std::int32_t>(std::int32_t(copyTop * targetSize.Y / viewSize.Y), 0, targetSize.Y);
		_waterCopyPass.SetScissor(Recti(0, copyTopTexel, targetSize.X, targetSize.Y - copyTopTexel));
#else
		// The console tiers rebuild the water over the whole view out of geometry (see Water.shader)
		const float top = 0.0f;
#endif

		if (auto* instanceBlock = _waterCommand.GetInstanceBlock()) {
			instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(1.0f, 0.0f, 1.0f, 0.0f);
			instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(cullingRect.W, cullingRect.H - top * invScale);
			instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(Colorf::White.Data());
		}
		if (auto* uniform = material.Uniform("uViewSizeInv")) {
			uniform->SetFloatValue(1.0f / viewSize.X, 1.0f / viewSize.Y);
		}
		if (auto* uniform = material.Uniform("uWaterLevel")) {
			uniform->SetFloatValue(water.Level / viewSize.Y);
		}
		if (auto* uniform = material.Uniform("uTime")) {
			uniform->SetFloatValue(water.Time);
		}
		if (auto* uniform = material.Uniform("uCameraPos")) {
			uniform->SetFloatValue(water.CameraPos.X, water.CameraPos.Y);
		}
		if (auto* uniform = material.Uniform("uWavePhase")) {
			uniform->SetFloatVector(water.WavePhase.Data());
		}
		if (auto* uniform = material.Uniform("uWaterBase")) {
			uniform->SetFloatVector(water.Base.Data());
		}
		if (auto* uniform = material.Uniform("uRaysBase")) {
			uniform->SetFloatValue(water.RaysBase);
		}
		if (auto* uniform = material.Uniform("uAmbientColor")) {
			uniform->SetFloatVector(GetShownAmbientLight().Data());
		}
		const Vector3f& colorTop = _levelHandler->_waterColorTop;
		const Vector3f& colorBottom = _levelHandler->_waterColorBottom;
		if (auto* uniform = material.Uniform("uWaterColorTop")) {
			uniform->SetFloatValue(colorTop.X, colorTop.Y, colorTop.Z, 1.0f);
		}
		if (auto* uniform = material.Uniform("uWaterColorBottom")) {
			uniform->SetFloatValue(colorBottom.X, colorBottom.Y, colorBottom.Z, 1.0f);
		}

		// After everything just behind the nearest layer in front (default visit order 0), before that layer
		const std::uint16_t depth = _levelHandler->GetWaterDepth();
		_waterCommand.SetLayer(std::uint16_t(depth - 1));
		_waterCommand.SetVisitOrder(0xFFFF);
		_waterCommand.SetTransformation(Matrix4x4f::Translation(cullingRect.X, cullingRect.Y + top * invScale, 0.0f));

#if defined(RHI_CAP_POSTPROCESSING)
		if (auto* uniform = material.Uniform("uTargetSizeInv")) {
			uniform->SetFloatValue(1.0f / std::max<std::int32_t>(targetSize.X, 1), 1.0f / std::max<std::int32_t>(targetSize.Y, 1));
		}
		material.SetTexture(0, *_waterCopyPass.GetTarget());
		if (!PreferencesCache::LowWaterQuality) {
			material.SetTexture(1, *_levelHandler->_noiseTexture);
		}
		// Everything below the water is drawn and copied first, then the water over it and the rest over that
		_view->RequestSplitAtKey(_waterCommand.GetLayerSortKey(), _waterCopyPasses);
#elif defined(WITH_RHI_SOFTWARE)
		// The software backend applies its per-row water to what is drawn so far when the scene gets to this draw
		const Rectf bounds = GetBounds();
		RHI::Device::SetPendingSoftwareWater(std::int32_t(bounds.X), std::int32_t(bounds.Y), std::int32_t(bounds.W), std::int32_t(bounds.H),
			water.Level, water.Time, water.CameraPos.Y);
#endif

		renderQueue.AddCommand(&_waterCommand);
	}

	void PlayerViewport::OnEndFrame()
	{
#if defined(RHI_CAP_POSTPROCESSING)
		Vector2f light = GetAmbientLightChannels(GetShownAmbientLight().W);
		_lightingView->SetClearColor(light.X, light.Y, 0.0f, 1.0f);
#endif
	}

	void PlayerViewport::UpdateCamera(float timeMult)
	{
		ZoneScopedC(0x4876AF);

		// Ambient Light Transition
		float ambientLightTarget = std::min(_ambientLightTarget, MaxAmbientLight);
		if (_levelHandler->_waterLighting == Formats::LevelSettingsChunk::WaterLighting::Depth && _targetActor != nullptr) {
			// Full light above the water, darker the deeper under it the player is, whatever the light of the level is
			float depth = _targetActor->GetPos().Y - _levelHandler->GetWaterLevel();
			ambientLightTarget = std::clamp(1.0f - (depth - WaterLightingStartDepth) / WaterLightingDepth, 0.0f, 1.0f);
		} else if (_levelHandler->_waterLighting == Formats::LevelSettingsChunk::WaterLighting::None && _levelHandler->_waterFullLight) {
			// JJ2+ shows the whole level in full light as soon as there is any water in it
			Recti levelBounds = _levelHandler->GetLevelBounds();
			if (_levelHandler->_waterLevel < float(levelBounds.Y + levelBounds.H)) {
				ambientLightTarget = 1.0f;
			}
		}
		if (_ambientLight.W != ambientLightTarget) {
			float step = timeMult * AmbientLightStep;
			if (std::abs(_ambientLight.W - ambientLightTarget) < step) {
				_ambientLight.W = ambientLightTarget;
			} else {
				_ambientLight.W += step * ((ambientLightTarget < _ambientLight.W) ? -1.0f : 1.0f);
			}
		}

		// Viewport bounds animation
		if (_viewBounds != _levelHandler->_viewBoundsTarget) {
			if (std::abs(_viewBounds.X - _levelHandler->_viewBoundsTarget.X) < 2.0f) {
				_viewBounds = _levelHandler->_viewBoundsTarget;
			} else {
				constexpr float TransitionSpeed = 0.02f;
				float dx = (_levelHandler->_viewBoundsTarget.X - _viewBounds.X) * TransitionSpeed * timeMult;
				_viewBounds.X += dx;
				_viewBounds.W -= dx;
			}
		}

		if (_freeCamera) {
			// Stays where it's put, at its own scale - screen = (world - center) * scale + half of the view
			Vector2f viewOrigin = _cameraPos * _cameraScale - GetViewportSize().As<float>() * 0.5f;
			// Of a scaled view, the pixels of the level aren't pixels of the view, and what an observer follows would shake by one
			if (!PreferencesCache::UnalignedViewport && !(_isObserverCamera && _cameraScale != 1.0f)) {
				viewOrigin = Vector2f(floorFast(viewOrigin.X), floorFast(viewOrigin.Y));
			}
			_camera->SetView(viewOrigin, 0.0f, _cameraScale);
			return;
		}

		if (_zoomProgress < 1.0f && !_zoomHeld) {
			// Cubic ease-in-out of the scale in log space, each step of the zoom looks as large as the one before
			_zoomProgress = std::min(_zoomProgress + timeMult / ViewTransitionDuration, 1.0f);
			float p = _zoomProgress;
			float t = (p < 0.5f ? 4.0f * p * p * p : 1.0f - 4.0f * (1.0f - p) * (1.0f - p) * (1.0f - p));
			_cameraScale = (_zoomProgress < 1.0f ? powf(_zoomFrom, 1.0f - t) : 1.0f);
		}

		if (_targetActor == nullptr) {
			return;
		}

		// The position to focus on; the leads and the shake are sized by the view, the bounds by what it shows of the level
		Vector2i halfView = GetViewportSize() / 2;
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (_isInCell) {
			// The cell can be only a half of the view
			halfView = GetUnzoomedViewSize() / 4;
		}
#endif
		Vector2f halfWorld = GetHalfWorldViewSize();
		Vector2f focusPos = _targetActor->GetPos();

		// Smooth, cumulative look-ahead. The camera base is locked to the player (see the clamp below), so the camera
		// never lags behind - this is purely a lead in the direction of travel. The lead eases toward a target that is
		// proportional to how much the player's speed exceeds CameraStickSpeed (so it builds up and decays gradually),
		// and is applied rounded to whole pixels (clamp below) so the player never shimmers - only clean 1px steps.
		// A player that has speed but didn't actually move (pushing into a wall) gets no lead.
		Vector2f focusSpeed = _targetActor->GetSpeed();
		Vector2f actualMovement = focusPos - _cameraLastPos;
		_cameraLastPos = focusPos;
		if (std::abs(actualMovement.X) < 0.01f) {
			focusSpeed.X = 0.0f;
		}
		if (std::abs(actualMovement.Y) < 0.01f) {
			focusSpeed.Y = 0.0f;
		}

		// How far the view is moved off the look-ahead and the vertical anchor onto the player itself, see below
		float centerOnTarget = 0.0f;

		if (PreferencesCache::EnableReforgedCamera) {
			Vector2f focusVelocity = Vector2f(std::abs(focusSpeed.X), std::abs(focusSpeed.Y));
			const bool movingX = (focusVelocity.X > CameraStickSpeed);
			const float speedLookAheadX = (movingX ? (focusVelocity.X - CameraStickSpeed) * LookAheadFactorX : 0.0f);
			float maxLookAheadY = halfView.Y * MaxLookAheadFraction;
			float targetLookAheadX;
			if (IsSmallView()) {
				// A small view always leads: by a resting amount in the direction the player faces, and by the usual
				// speed lead on top of that while moving. Moving points it at once; a player standing still has to
				// keep facing the other way for a moment before it follows, so turning round to shoot does not swing
				// the view (see SmallViewIdleLeadFraction)
				if (movingX) {
					_lookAheadDirectionX = (focusSpeed.X < 0.0f ? -1.0f : 1.0f);
					_lookAheadTurnTime = 0.0f;
				} else if ((_targetActor->IsFacingLeft() ? -1.0f : 1.0f) != _lookAheadDirectionX) {
					_lookAheadTurnTime += timeMult;
					if (_lookAheadTurnTime >= SmallViewTurnDelay) {
						_lookAheadDirectionX = -_lookAheadDirectionX;
						_lookAheadTurnTime = 0.0f;
					}
				} else {
					_lookAheadTurnTime = 0.0f;
				}
				targetLookAheadX = _lookAheadDirectionX * std::min(halfView.X * SmallViewIdleLeadFraction + speedLookAheadX,
					halfView.X * SmallViewMaxLookAheadFraction);
			} else {
				targetLookAheadX = (movingX ? (focusSpeed.X < 0.0f ? -1.0f : 1.0f) * std::min(speedLookAheadX, halfView.X * MaxLookAheadFraction) : 0.0f);
			}
			float targetLookAheadY = (focusVelocity.Y > CameraStickSpeed
				? (focusSpeed.Y < 0.0f ? -1.0f : 1.0f) * std::min((focusVelocity.Y - CameraStickSpeed) * LookAheadFactorY, maxLookAheadY) : 0.0f);
			// Ease the look-ahead toward its target, but once the player has stopped and the lead is within a few pixels
			// of where it rests (zero, or the resting lead of a small view), freeze it instead of crawling the rest of
			// the way: the camera is pixel-snapped, so easing through the last few pixels shows up as visible 1px jumps.
			// Holding the small difference avoids that; easing resumes the moment the player moves again.
			static constexpr float LookAheadFreezeThreshold = 4.0f;
			if (movingX || std::abs(targetLookAheadX - _cameraDistanceFactor.X) >= LookAheadFreezeThreshold) {
				_cameraDistanceFactor.X = lerpByTime(_cameraDistanceFactor.X, targetLookAheadX, LookAheadSmoothing, timeMult);
			}
			if (targetLookAheadY != 0.0f || std::abs(_cameraDistanceFactor.Y) >= LookAheadFreezeThreshold) {
				_cameraDistanceFactor.Y = lerpByTime(_cameraDistanceFactor.Y, targetLookAheadY, LookAheadSmoothing, timeMult);
			}

			// Vertical deadzone: hold the camera's vertical anchor while the player stays within +-VerticalDeadzone of it,
			// so small bumps on uneven ground (steps, slopes, landing jitter) don't make the view bob. Snap to follow once
			// the player leaves the band, and recenter slowly within it (freezing when nearly centered, to avoid a 4px
			// crawl) so the camera doesn't stay offset after a jump. The anchor stays whole-pixel and is floored downstream,
			// so the player itself stays crisp - this only desensitizes the vertical follow, it doesn't smear it.
			float verticalOffset = focusPos.Y - _cameraViewCenterY;
			if (verticalOffset > VerticalDeadzone) {
				_cameraViewCenterY = focusPos.Y - VerticalDeadzone;
			} else if (verticalOffset < -VerticalDeadzone) {
				_cameraViewCenterY = focusPos.Y + VerticalDeadzone;
			} else if (std::abs(verticalOffset) >= VerticalRecenterThreshold) {
				_cameraViewCenterY = lerpByTime(_cameraViewCenterY, focusPos.Y, VerticalRecenter, timeMult);
			}

			// The weapon wheel ends up in the middle of the view (see HUD::DrawWeaponWheel()), which is not where the
			// player is while the view leads, so the view moves onto the player while the wheel is held open, and back
			// once it's released. Both the look-ahead and the anchor keep being tracked underneath, so it goes back to
			// where they are by then, not to where they were when the wheel was opened.
			bool wheelOpen = false;
			if (auto* player = runtime_cast<Actors::Player>(_targetActor); player != nullptr && !IsInCell()) {
				wheelOpen = (_levelHandler->_hud != nullptr && _levelHandler->_hud->IsWeaponWheelOpen(player->GetPlayerIndex()));
			}
			if (wheelOpen) {
				_centerOnTargetProgress = std::min(_centerOnTargetProgress + timeMult / CenterOnTargetDuration, 1.0f);
			} else if (_centerOnTargetProgress > 0.0f) {
				_centerOnTargetProgress = std::max(_centerOnTargetProgress - timeMult / CenterOnTargetReturnDuration, 0.0f);
			}
			// Eased in and out (smoothstep), so the view neither lurches off nor stops dead
			centerOnTarget = _centerOnTargetProgress * _centerOnTargetProgress * (3.0f - 2.0f * _centerOnTargetProgress);
		} else {
			// The original's camera, measured tick by tick: where the player was a tick ago, plus a lead on each
			// axis whose step eases halfway towards a limit every tick and never takes more than half of what is
			// left. The lead is aimed by the direction held, at a distance set by the speed; the keys and the speed
			// are the previous frame's, as the original reads them a tick late. No vertical lead except the
			// buttstomp, and no deadzone.
			float ticks = timeMult * Actors::Player::LegacyFrameRateScale;
			float halfKeep = std::pow(0.5f, ticks);
			float targetX = 0.0f;
			float limitX;
			if (_legacyCameraDirection == 0) {
				limitX = (std::abs(_legacyCameraSpeed) > 0.001f ? LegacyCameraStepReleased : LegacyCameraStepHeld);
			} else if (_legacyCameraDirection * _legacyCameraSpeed < 0.0f) {
				limitX = LegacyCameraStepReversed;
			} else {
				targetX = std::clamp(LegacyCameraLeadPerSpeed * _legacyCameraSpeed, -float(halfView.X), float(halfView.X));
				limitX = (_legacyCameraDirection * _cameraDistanceFactor.X < 0.0f ? LegacyCameraStepReleased : LegacyCameraStepHeld);
			}
			StepLegacyLead(_cameraDistanceFactor.X, _legacyLeadStep.X, targetX, limitX, ticks, halfKeep);

			float limitY = (_legacyCameraDrop == 0.0f || std::abs(_cameraDistanceFactor.Y) < LegacyCameraDropFastRange
				? LegacyCameraStepReversed : LegacyCameraStepReleased);
			StepLegacyLead(_cameraDistanceFactor.Y, _legacyLeadStep.Y, _legacyCameraDrop, limitY, ticks, halfKeep);
			_cameraViewCenterY = focusPos.Y;

			// The original moves the view halfway to its target every tick, so it trails a tick behind a steady
			// move and eases in after a stop instead of snapping; a move too long for one tick is a teleport
			Vector2f movementPerTick = (ticks > 0.0f ? actualMovement / ticks : Vector2f::Zero);
			if (std::abs(movementPerTick.X) > LegacyCameraMaxTrail || std::abs(movementPerTick.Y) > LegacyCameraMaxTrail) {
				_legacyCameraTrail = Vector2f::Zero;
			} else {
				_legacyCameraTrail = (_legacyCameraTrail + actualMovement) * halfKeep;
			}

			if (auto* player = runtime_cast<Actors::Player>(_targetActor)) {
				_legacyCameraDirection = player->GetCameraLeadDirection();
				_legacyCameraDrop = player->GetCameraVerticalOffset();
				_legacyLookOffset = player->GetCameraLookOffset();
			} else {
				_legacyCameraDirection = 0;
				_legacyCameraDrop = 0.0f;
				_legacyLookOffset = 0.0f;
			}
			_legacyCameraSpeed = _targetActor->GetSpeed().X / Actors::Player::LegacyFrameRateScale;
		}

		// The shake after a buttstomp landed, with either camera: always up, and a little to the right
		{
			float ticks = timeMult * Actors::Player::LegacyFrameRateScale;
			if (auto* player = runtime_cast<Actors::Player>(_targetActor)) {
				if (player->ConsumeStompLanding()) {
					_legacyQuakeTicks = Actors::Player::LegacyStompQuakeTicks;
				}
			}
			// The original's camera waits until its own pan after the stomp is over
			bool panned = (!PreferencesCache::EnableReforgedCamera && (_legacyLookOffset != 0.0f || std::abs(_cameraDistanceFactor.Y) >= 1.0f));
			if (_legacyQuakeTicks > 0.0f && !panned) {
				_legacyQuakeTicks = std::max(_legacyQuakeTicks - ticks, 0.0f);
				// A new offset once per original tick
				_legacyQuakeAccum += ticks;
				if (_legacyQuakeAccum >= 1.0f) {
					_legacyQuakeAccum -= std::floor(_legacyQuakeAccum);
					_legacyQuakeOffset.X = nCine::Random().NextFloat(0.0f, 2.0f);
					_legacyQuakeOffset.Y = -nCine::Random().NextFloat(0.0f, 2.0f) * _legacyQuakeTicks;
				}
			} else {
				_legacyQuakeOffset = Vector2f::Zero;
				_legacyQuakeAccum = 1.0f;
			}
			// Measured in the original: the view only moves halfway to the shaken spot each tick, which softens it
			float halfKeep = std::pow(0.5f, ticks);
			_legacyQuakeShown = _legacyQuakeShown * halfKeep + _legacyQuakeOffset * (1.0f - halfKeep);
		}

		if (_shakeDuration > 0.0f) {
			_shakeDuration -= timeMult;

			if (_shakeDuration <= 0.0f) {
				_shakeOffset = Vector2f::Zero;
			} else {
				float shakeFactor = 0.1f * timeMult;
				_shakeOffset.X = lerp(_shakeOffset.X, nCine::Random().NextFloat(-0.2f, 0.2f) * halfView.X, shakeFactor) * std::min(_shakeDuration * 0.1f, 1.0f);
				_shakeOffset.Y = lerp(_shakeOffset.Y, nCine::Random().NextFloat(-0.2f, 0.2f) * halfView.Y, shakeFactor) * std::min(_shakeDuration * 0.1f, 1.0f);
			}
		}

		// The camera base is the player's position plus the look-ahead rounded to a whole pixel: a constant integer
		// offset between the floored player sprite and the floored camera is what keeps the player pixel-crisp (it does
		// clean 1px steps as the lead grows/shrinks, never sub-pixel shimmer). Then clamp to the level bounds.
		// The offset to where the view settles once it's on the player is taken the same way, without the shake (the HUD
		// doesn't shake) and aligned like the view, so the weapon wheel moves in the same whole-pixel steps as the level
		Vector2f lookAhead = _cameraDistanceFactor * (1.0f - centerOnTarget);
		if (!PreferencesCache::EnableReforgedCamera) {
			lookAhead -= _legacyCameraTrail;
			lookAhead.Y += _legacyLookOffset;
		}
		float viewCenterY = lerp(_cameraViewCenterY, focusPos.Y, centerOnTarget);
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (_isInCell) {
			// Limited and placed together with the other views, see DynamicSplitscreen::Update()
			_centerOnTargetOffset = Vector2f::Zero;
			_cameraFocusPos = Vector2f(focusPos.X + roundFast(lookAhead.X), focusPos.Y + roundFast(viewCenterY - focusPos.Y + lookAhead.Y));
			if (_cameraFixedX) {
				_cameraFocusPos.X = _cameraFixedPos.X;
			}
			if (_cameraFixedY) {
				_cameraFocusPos.Y = _cameraFixedPos.Y;
			}
			return;
		}
#endif
		const auto alignView = [](float pos) { return (PreferencesCache::UnalignedViewport ? pos : floorFast(pos)); };
		_centerOnTargetOffset = Vector2f::Zero;
		Vector2f fixedPos = _viewBounds.Center();
		if (_viewBounds.W > halfWorld.X * 2.0f) {
			const float minX = _viewBounds.X + halfWorld.X, maxX = _viewBounds.X + _viewBounds.W - halfWorld.X;
			fixedPos.X = std::clamp(_cameraFixedPos.X, minX, maxX);
			const float cameraX = std::clamp(focusPos.X + roundFast(lookAhead.X), minX, maxX);
			_cameraPos.X = alignView(cameraX + _shakeOffset.X + _legacyQuakeShown.X);
			_centerOnTargetOffset.X = alignView(std::clamp(focusPos.X, minX, maxX)) - alignView(cameraX);
		} else {
			_cameraPos.X = floorFast(_viewBounds.X + _viewBounds.W * 0.5f + _shakeOffset.X);
		}
		if (_viewBounds.H > halfWorld.Y * 2.0f) {
			const float minY = _viewBounds.Y + halfWorld.Y - 1.0f, maxY = _viewBounds.Y + _viewBounds.H - halfWorld.Y - 2.0f;
			fixedPos.Y = std::clamp(_cameraFixedPos.Y, minY, maxY);
			// The vertical anchor is off the player by whole pixels too - floored on its own while it eases back onto the
			// player, it stepped in other frames than the player did, which shook by a pixel on a moving platform
			const float cameraY = std::clamp(focusPos.Y + roundFast(viewCenterY - focusPos.Y + lookAhead.Y), minY, maxY);
			_cameraPos.Y = alignView(cameraY + _shakeOffset.Y + _legacyQuakeShown.Y);
			_centerOnTargetOffset.Y = alignView(std::clamp(focusPos.Y, minY, maxY)) - alignView(cameraY);
		} else {
			_cameraPos.Y = floorFast(_viewBounds.Y + _viewBounds.H * 0.5f + _shakeOffset.Y);
		}
		if (!PreferencesCache::EnableReforgedCamera) {
			// The original's camera doesn't move onto the player for the wheel, so the wheel stays in the middle
			_centerOnTargetOffset = Vector2f::Zero;
		}

		// A script may fix the camera on an axis (cameraFreeze() of JJ2+), it stays in the level there too, and the view doesn't
		// move onto the player for the wheel either. It's followed underneath all the same, so letting go of the camera
		// eases back to where it would be by then.
		if (_cameraFixedX) {
			_cameraPos.X = alignView(fixedPos.X + _shakeOffset.X);
			_centerOnTargetOffset.X = 0.0f;
		}
		if (_cameraFixedY) {
			_cameraPos.Y = alignView(fixedPos.Y + _shakeOffset.Y);
			_centerOnTargetOffset.Y = 0.0f;
		}
		// Getting there, or back onto the player, eased in and out, unless it was instant
		if (_cameraEaseProgress < 1.0f) {
			_cameraEaseProgress = std::min(_cameraEaseProgress + timeMult / CameraFixEaseDuration, 1.0f);
			float t = _cameraEaseProgress * _cameraEaseProgress * (3.0f - 2.0f * _cameraEaseProgress);
			_cameraPos = Vector2f(alignView(lerp(_cameraEaseFrom.X, _cameraPos.X, t)), alignView(lerp(_cameraEaseFrom.Y, _cameraPos.Y, t)));
		}

		ApplyCameraView();
	}

	void PlayerViewport::ApplyCameraView()
	{
		// Screen = (world - center) * scale + half of the view in whole pixels, not snapped, so a zoom ends exactly where the unscaled view is
		_camera->SetView(_cameraPos * _cameraScale - (GetViewportSize() / 2).As<float>(), 0.0f, _cameraScale);
	}

	Vector2f PlayerViewport::GetHalfWorldViewSize() const
	{
		return (GetViewportSize() / 2).As<float>() / _cameraScale;
	}

	void PlayerViewport::StartViewTransition(float fromScale, bool held)
	{
		if (_freeCamera || !(fromScale > 0.0f)) {
			return;
		}

		// Relative to what is shown now, which may be the middle of another transition
		fromScale *= _cameraScale;
		if (std::abs(fromScale - 1.0f) < 0.01f) {
			return;
		}

		_zoomFrom = fromScale;
		_zoomProgress = 0.0f;
		_zoomHeld = held;
		_cameraScale = fromScale;
	}

	void PlayerViewport::ReleaseViewTransition()
	{
		_zoomHeld = false;
	}

	void PlayerViewport::ShakeCameraView(float duration)
	{
		if (_shakeDuration < duration) {
			_shakeDuration = duration;
		}
	}

	void PlayerViewport::OverrideCamera(CameraOverride modeX, float x, CameraOverride modeY, float y, bool centered, bool instant)
	{
		// Kept as the center of the view. Fixed where it already is, it isn't moved again, which a script that fixes it each
		// frame relies on to get there; anything else eases from where the camera is now, so both axes can share the easing.
		Vector2i halfView = GetUnzoomedViewSize() / 2;
		Vector2f center = (centered ? Vector2f(x, y) : Vector2f(x + float(halfView.X), y + float(halfView.Y)));
		bool changed = false;
		if (modeX != CameraOverride::Keep && !(modeX == CameraOverride::Fix && _cameraFixedX && _cameraFixedPos.X == center.X)) {
			_cameraFixedX = (modeX == CameraOverride::Fix);
			_cameraFixedPos.X = center.X;
			changed = true;
		}
		if (modeY != CameraOverride::Keep && !(modeY == CameraOverride::Fix && _cameraFixedY && _cameraFixedPos.Y == center.Y)) {
			_cameraFixedY = (modeY == CameraOverride::Fix);
			_cameraFixedPos.Y = center.Y;
			changed = true;
		}
		if (changed) {
			_cameraEaseFrom = _cameraPos;
			_cameraEaseProgress = (instant ? 1.0f : 0.0f);
		}
	}

	void PlayerViewport::WarpCameraToTarget(bool fast)
	{
		if (_freeCamera || _targetActor == nullptr) {
			return;
		}

		// The camera base is locked to the player, so warping just means placing it on the player and resetting the
		// movement-tracking reference. A non-fast (hard) warp also resets the look-ahead, so it starts where it rests.
		Vector2f focusPos = _targetActor->GetPos();
		_cameraPos = focusPos;
		_cameraLastPos = focusPos;
		_cameraViewCenterY = focusPos.Y;
		// Nothing to ease from, a fixed camera is put where it's fixed by the next update
		_cameraEaseProgress = 1.0f;
		if (!fast) {
			ResetLookAhead();
		}
	}

	void PlayerViewport::ResetLookAhead()
	{
		if (_targetActor == nullptr) {
			_cameraDistanceFactor = Vector2f::Zero;
			return;
		}

		// Centred, except in a small view of the reforged camera, which rests on a lead in the direction the player
		// faces - set straight away, so a level start or a respawn does not open with the view drifting by itself
		_lookAheadDirectionX = (_targetActor->IsFacingLeft() ? -1.0f : 1.0f);
		_lookAheadTurnTime = 0.0f;
		_legacyLeadStep = Vector2f::Zero;
		_legacyCameraTrail = Vector2f::Zero;
		_legacyCameraSpeed = 0.0f;
		_legacyCameraDrop = 0.0f;
		_legacyCameraDirection = 0;
		const bool leads = (PreferencesCache::EnableReforgedCamera && IsSmallView());
		_cameraDistanceFactor = Vector2f(leads ? _lookAheadDirectionX * (GetViewportSize().X / 2) * SmallViewIdleLeadFraction : 0.0f, 0.0f);
	}

	void PlayerViewport::SetFreeCamera(Vector2f center, float scale, bool isObserver)
	{
		_freeCamera = true;
		_isObserverCamera = isObserver;
		_cameraPos = center;
		_cameraLastPos = center;
		_cameraScale = (scale > 0.0f ? scale : 1.0f);
		_zoomProgress = 1.0f;
		_zoomHeld = false;
		_shakeDuration = 0.0f;
		_shakeOffset = Vector2f::Zero;
	}

	void PlayerViewport::SetFollowCamera()
	{
		_freeCamera = false;
		_isObserverCamera = false;
		_cameraScale = 1.0f;
		_zoomProgress = 1.0f;
		_zoomHeld = false;
		WarpCameraToTarget(false);
	}

	Vector2f PlayerViewport::GetWorldViewSize() const
	{
		return GetViewportSize().As<float>() / _cameraScale;
	}

	Vector2f PlayerViewport::GetGameViewSize() const
	{
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (_isInCell) {
			// Twice as far as the player can see, who isn't in the center
			const Vector2f pos = (_targetActor != nullptr ? _targetActor->GetPos() : _cameraPos);
			const Vector2f size = GetUnzoomedViewSize().As<float>();
			return (_isCellShown ? Vector2f(
				std::max(size.X, std::max(pos.X - _cellArea.X, _cellArea.X + _cellArea.W - pos.X) * 2.0f),
				std::max(size.Y, std::max(pos.Y - _cellArea.Y, _cellArea.Y + _cellArea.H - pos.Y) * 2.0f)) : size);
		}
#endif
		return (_isObserverCamera ? GetViewportSize().As<float>() : GetWorldViewSize());
	}

	Vector2f PlayerViewport::WorldToView(Vector2f worldPos) const
	{
		return (worldPos - _cameraPos) * _cameraScale + (GetViewportSize() / 2).As<float>();
	}

	Vector2f PlayerViewport::ViewToWorld(Vector2f viewPos) const
	{
		return (viewPos - (GetViewportSize() / 2).As<float>()) / _cameraScale + _cameraPos;
	}

	bool PlayerViewport::IsSmallView() const
	{
		// Only the width: it is what the horizontal lead has to fit in, and the one that shrinks in a narrow view
		return (GetUnzoomedViewSize().X <= LevelHandler::DefaultWidth / 2);
	}
}