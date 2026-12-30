#include "UpscaleRenderPass.h"
#include "../ContentResolver.h"
#include "../PreferencesCache.h"

#include "../../nCine/Application.h"
#include "../../nCine/Graphics/RenderQueue.h"
#include "../../nCine/Graphics/Viewport.h"
#include "../../nCine/Graphics/RHI/RhiFwd.h"	// RHI_CAP_POSTPROCESSING must be resolved before the #if below

#include <algorithm>
#include <cmath>

#if !defined(RHI_CAP_POSTPROCESSING)
// The direct tier (no shaders or no framebuffers - the software backend today, fixed-function console
// backends later) renders straight into the backend screen framebuffer, whose size the pass drives via
// Device::ResizeScreenFramebuffer (part of the no-shader presentation contract, see RhiFwd.h)
#	include "../../nCine/Graphics/RHI/Rhi.h"
#endif

namespace Jazz2::Rendering
{
	// Layer assigned to an overlay layer's composite command so it is drawn on top of the scene composite (layer 0), but
	// below windows shown over the game (see UI::Windows::Painter::BaseDepth)
	static constexpr std::uint16_t OverlayCompositeLayer = 50000;

	Vector2i UpscaleRenderPass::CalculateViewSize(std::int32_t targetWidth, std::int32_t targetHeight, std::int32_t defaultWidth, std::int32_t defaultHeight)
	{
#if defined(WITH_RHI_GXM)
		// The preference sizes the frame surface itself on the Vita's native backend (see PreferencesCache::
		// ApplyRenderingResolution()), which the target size already reflects, so it is not applied twice
		const std::int32_t maxWidth = defaultWidth;
		const std::int32_t maxHeight = defaultHeight;
#else
		const std::int32_t maxWidth = std::max<std::int32_t>(defaultWidth * PreferencesCache::RenderingResolutionPercent / 100, 1);
		const std::int32_t maxHeight = std::max<std::int32_t>(defaultHeight * PreferencesCache::RenderingResolutionPercent / 100, 1);
#endif

		// The view is fitted to the ratio the drawable is DISPLAYED at, which is not always the ratio of its
		// own pixel counts: the PlayStation 2 renders 640x448 (1.43) and a television shows it as 4:3, so
		// fitting the view to 640/448 there produced a view the hardware then stretched by a further 7%
		// vertically - everything in the game was that much too tall. A Wii whose system settings say the
		// television is widescreen is the same question the other way round: it renders the same 640x480 and
		// asks the set to stretch it to 16:9. Where a pixel is square - every other target, and the Wii on a
		// 4:3 set - the correction is exactly 1 and this is the ratio it always was.
		const IGfxDevice& gfxDevice = theApplication().GetGfxDevice();
		const float drawableRatio = gfxDevice.GetDrawableAspect();
		const float pixelAspect = (drawableRatio > 0.0f && drawableRatio < HUGE_VALF ? gfxDevice.GetDisplayAspect() / drawableRatio : 1.0f);
		float currentRatio = ((float)targetWidth / targetHeight) * pixelAspect;

		// A zero-sized target is not hypothetical - a minimized window reports one, and so does a resize
		// delivered after the surface is gone - and 0/0 is a NaN that every comparison below is false for,
		// including the clamp. It would reach `(std::int32_t)roundf()` unclamped, which is undefined: the
		// x86-64 conversion happens to yield INT_MIN and hides it, but the R5900 and PowerPC saturate to
		// INT_MAX, and a two-billion-pixel view size is then handed to the framebuffer allocation. Anything
		// not a usable ratio falls back to the bound's own, which is what the three-branch form this
		// replaced did implicitly by taking an integer `std::min()` in its last arm.
		if (!(currentRatio > 0.0f && currentRatio < HUGE_VALF)) {
			currentRatio = (float)std::max<std::int32_t>(maxWidth, 1) / (float)std::max<std::int32_t>(maxHeight, 1);
		}

		// The largest box of that ratio fitting inside both the bound and the target's own pixel dimensions.
		// Written as a fit rather than as three branches on how the two ratios compare, because the ratio the
		// view has to keep is no longer the target's own: where the two used to be the same number, the
		// "equal" branch could take the width from one and the height from the other and still be right, and
		// once they are not, it cannot - a widescreen Wii (640x480 shown as 16:9, against a 720x405 bound
		// whose ratio is also 16:9) came out 640x405, which is neither.
		float w, h;
		const float heightLimit = (float)std::min(maxHeight, targetHeight);
		if (currentRatio > StandardAspect + 0.01f) {
			// Wider than 16:9 keeps the rows of the bound, see CalculateGameArea() for the world
			h = heightLimit;
			w = h * currentRatio;
			if (w > (float)targetWidth) {
				w = (float)targetWidth;
				h = w / currentRatio;
			}
		} else {
			w = (float)std::min(maxWidth, targetWidth);
			h = w / currentRatio;
			if (h > heightLimit) {
				h = heightLimit;
				w = h * currentRatio;
			}
		}
		return Vector2i(std::max<std::int32_t>((std::int32_t)roundf(w), 1), std::max<std::int32_t>((std::int32_t)roundf(h), 1));
	}

	Recti UpscaleRenderPass::CalculateGameArea(Vector2i viewSize, float maxAspect)
	{
		std::int32_t width = viewSize.X;
		if (viewSize.Y > 0 && (float)viewSize.X > (float)viewSize.Y * maxAspect + 1.0f) {
			width = std::max<std::int32_t>((std::int32_t)roundf((float)viewSize.Y * maxAspect), 1);
		}
		return Recti((viewSize.X - width) / 2, 0, width, viewSize.Y);
	}

	Vector2i UpscaleRenderPass::CalculateFairViewSize(std::int32_t targetWidth, std::int32_t targetHeight, std::int32_t boundWidth, std::int32_t boundHeight, float maxAspect)
	{
		Vector2i viewSize = CalculateViewSize(targetWidth, targetHeight, boundWidth, boundHeight);
		float ratio = (float)viewSize.X / (float)std::max<std::int32_t>(viewSize.Y, 1);
		if (ratio <= StandardAspect + 0.01f) {
			return viewSize;
		}

		// The width of the bound with fewer rows, the rows of the widest one beyond
		float fillRatio = std::min(ratio, std::max(maxAspect, StandardAspect));
		std::int32_t rows = std::clamp<std::int32_t>((std::int32_t)roundf((float)boundWidth / fillRatio), 1, boundHeight);
		return CalculateViewSize(targetWidth, targetHeight, boundWidth, rows);
	}

	void UpscaleRenderPass::SetClearEveryFrame(bool value)
	{
		if (_view == nullptr) {
			return;
		}
#if defined(RHI_CAP_POSTPROCESSING)
		_view->SetClearMode(value ? Viewport::ClearMode::EveryFrame : Viewport::ClearMode::Never);
		_view->SetClearColor(0.0f, 0.0f, 0.0f, 1.0f);
#else
		// The direct tier draws into the screen buffer, which the backend clears once per frame
		static_cast<void>(value);
#endif
	}

	void UpscaleRenderPass::SetOverlayInput(Texture* texture)
	{
		_overlayInput = texture;
	}

#if !defined(DISABLE_RESCALE_SHADERS)
	// The variant of a rescale shader changing the whole picture that shows an overlay with the scene, Count for the others
	static PrecompiledShader GetWholePictureOverlayShader(RescaleMode mode)
	{
		switch (mode) {
			case RescaleMode::CrtScanlines: return PrecompiledShader::ResizeCrtScanlinesOverlay;
			case RescaleMode::CrtShadowMask: return PrecompiledShader::ResizeCrtShadowMaskOverlay;
			case RescaleMode::CrtApertureGrille: return PrecompiledShader::ResizeCrtApertureGrilleOverlay;
			case RescaleMode::Monochrome: return PrecompiledShader::ResizeMonochromeOverlay;
			default: return PrecompiledShader::Count;
		}
	}
#endif

	bool UpscaleRenderPass::RescalesWholePicture()
	{
#if defined(DISABLE_RESCALE_SHADERS)
		return false;
#else
		PrecompiledShader shader = GetWholePictureOverlayShader(PreferencesCache::ActiveRescaleMode & RescaleMode::TypeMask);
		// Not compiled where there is no larger view
		return (shader != PrecompiledShader::Count && ContentResolver::Get().GetShader(shader) != nullptr);
#endif
	}

	Shader* UpscaleRenderPass::GetEdgeRescaleShader()
	{
#if !defined(DISABLE_RESCALE_SHADERS)
		auto& resolver = ContentResolver::Get();
		switch (PreferencesCache::ActiveRescaleMode & RescaleMode::TypeMask) {
			case RescaleMode::HQ2x: return resolver.GetShader(PrecompiledShader::ResizeHQ2x);
			case RescaleMode::_3xBrz: return resolver.GetShader(PrecompiledShader::Resize3xBrz);
			case RescaleMode::Sabr: return resolver.GetShader(PrecompiledShader::ResizeSabr);
			case RescaleMode::CleanEdge: return resolver.GetShader(PrecompiledShader::ResizeCleanEdge);
			default: break;
		}
#endif
		return nullptr;
	}

	Vector2i UpscaleRenderPass::GetMultipleSize(Vector2i size, Vector2i targetSize)
	{
		float widthRatio, heightRatio;
		float widthFrac = modff((float)targetSize.X / size.X, &widthRatio);
		float heightFrac = modff((float)targetSize.Y / size.Y, &heightRatio);

		return Vector2i((std::int32_t)(widthFrac > 0.004f ? (size.X * (widthRatio + 1)) : targetSize.X),
			(std::int32_t)(heightFrac > 0.004f ? (size.Y * (heightRatio + 1)) : targetSize.Y));
	}

	void UpscaleRenderPass::Initialize(std::int32_t width, std::int32_t height, std::int32_t targetWidth, std::int32_t targetHeight, std::int32_t supersample, bool overlay, bool nativeOutput)
	{
		_logicalSize = Vector2i(width, height);

#if defined(DEATH_TARGET_VITA)
		// Supersampling is a GPU-only quality mode too costly for the Vita, and its resolve step would need the
		// antialiasing shader that vitaGL cannot compile at runtime (not precompiled there - see ContentResolver).
		// Forcing it to 1, together with the disabled AA option below, keeps the AA subpass from ever being created.
		_supersample = 1;
#else
		// An overlay layer (the HUD) is always at native resolution, only the scene is supersampled
		_supersample = (overlay ? 1 : (supersample > 1 ? supersample : 1));
#endif

#if !defined(RHI_CAP_POSTPROCESSING)
		// Direct tier: render at the internal/logical resolution directly into the screen framebuffer
		// through a textureless viewport; the backend's presentation stretches it to the display. This
		// bypasses the intermediate scene FBO and the rescale/antialiasing shader passes entirely (there
		// is nothing to blit). Supersampling is a full-tier quality mode, so it is forced off here.
		_supersample = 1;
		_targetSize = Vector2f((float)targetWidth, (float)targetHeight);

		// Size the backend screen framebuffer to the logical resolution; the presentation layer follows this size
		RHI::Device::ResizeScreenFramebuffer(width, height);

		_camera.SetOrthoProjection(0.0f, static_cast<float>(width), 0.0f, static_cast<float>(height));
		_camera.SetView(0, 0, 0, 1);

		if (_view == nullptr) {
			_node = std::make_unique<SceneNode>();
			_node->SetVisitOrderState(SceneNode::VisitOrderState::Disabled);

			_view = std::make_unique<Viewport>();
			_view->SetRootNode(_node.get());
			_view->SetCamera(&_camera);
			_view->SetClearMode(Viewport::ClearMode::Never);
		}
		_view->SetViewportRect(Recti(0, 0, width, height));

		// No rescale/antialiasing subpass on the direct tier; OnDraw is a no-op (nothing to blit)
		_antialiasing._view = nullptr;
#else
		// The scene is always drawn in [0, width]x[0, height] coordinates (the ortho projection below), but the target
		// texture may be rendered at a higher resolution. This is used for splitscreen zoom-out, where each player's
		// composite would otherwise be minified into a small region of a native-resolution framebuffer (effectively
		// halving its resolution); supersampling the framebuffer keeps the per-player image at full resolution, while
		// the HUD and combine geometry keep using the unchanged logical coordinate space.
		std::int32_t textureWidth = width * _supersample;
		std::int32_t textureHeight = height * _supersample;

		// An overlay layer needs an alpha channel so the scene shows through where nothing is drawn
		Texture::Format targetFormat = (overlay ? Texture::Format::RGBA8 : Texture::ColorTargetFormat);

		_targetSize = Vector2f((float)targetWidth, (float)targetHeight);

		// The antialiasing subpass renders the (possibly rescaled) image to an integer multiple of the source resolution
		// and then bicubically resolves it down to the window. It runs when explicitly enabled, and always when the
		// scene is supersampled: there the source resolution doesn't evenly divide the window, so a plain upscale
		// shimmers as the camera moves; the subpass turns it into a clean integer upscale followed by a smooth
		// downsample. The integer multiple is computed from the actual (supersampled) texture size. Never for the overlay.
		bool useAntialiasing = ((PreferencesCache::ActiveRescaleMode & RescaleMode::UseAntialiasing) == RescaleMode::UseAntialiasing);
#if defined(DEATH_TARGET_VITA)
		// The antialiasing resolve shader is unavailable on Vita, so the subpass is always off here - supersampling
		// is likewise forced to 1 above, making this condition false.
		useAntialiasing = false;
#endif
		if (nativeOutput) {
			// Already at the size it's shown at, there is nothing to resolve
			useAntialiasing = false;
		}
		const bool inputIsRescaled = (_inputIsRescaled && !overlay && !nativeOutput);
		if (inputIsRescaled) {
			// As large as the output of the shader would be
			const Vector2i size = (useAntialiasing ? GetMultipleSize(Vector2i(width, height), Vector2i(targetWidth, targetHeight)) : Vector2i(targetWidth, targetHeight));
			textureWidth = size.X;
			textureHeight = size.Y;
		}
		bool resolvesSupersampling = (_supersample > 1);
		Vector2i sourceSize = Vector2i(textureWidth, textureHeight);
#if !defined(DISABLE_RESCALE_SHADERS)
		if (resolvesSupersampling && !overlay && !nativeOutput && RescalesWholePicture()) {
			// Its pattern belongs to the pixels of the output, it would be scaled with them, so it's the same as without supersampling
			resolvesSupersampling = false;
			sourceSize = Vector2i(width, height);
		}
#endif
		// An overlay straight on the screen over a scene of another size gets the coverage-keeping rescale/AA variants
		const bool overlayRescaled = (overlay && HasExtendedView && (targetWidth != width || targetHeight != height));
		// Backends where the subpass is too expensive resolve supersampling alone with a linear screen pass instead
		// (see RHI_LINEAR_SUPERSAMPLE_RESOLVE in RhiFwd.h); a rescale shader still gets the subpass it expects
		bool linearResolve = false;
#if defined(RHI_LINEAR_SUPERSAMPLE_RESOLVE)
		linearResolve = (!overlay && _supersample > 1 && !useAntialiasing &&
			(PreferencesCache::ActiveRescaleMode & RescaleMode::TypeMask) == RescaleMode::None);
#endif
		if ((!overlay || overlayRescaled) && (resolvesSupersampling || useAntialiasing) && !linearResolve) {
			const Vector2i requiredSize = GetMultipleSize(sourceSize, Vector2i(targetWidth, targetHeight));
			std::int32_t requiredWidth = requiredSize.X;
			std::int32_t requiredHeight = requiredSize.Y;

			if (std::abs(requiredWidth - targetWidth) > 2 || std::abs(requiredHeight - targetHeight) > 2) {
				// An overlay keeps its coverage through the resolve too
				if (_antialiasing._target == nullptr) {
					_antialiasing._target = std::make_unique<Texture>(nullptr, targetFormat, requiredWidth, requiredHeight);
				} else {
					_antialiasing._target->Init(nullptr, targetFormat, requiredWidth, requiredHeight);
				}
				_antialiasing._target->SetMinFiltering(SamplerFilter::Linear);
				_antialiasing._target->SetMagFiltering(SamplerFilter::Linear);
				_antialiasing._target->SetWrap(SamplerWrapping::ClampToEdge);

				_antialiasing._targetSize = _targetSize;
				_targetSize = Vector2f((float)requiredWidth, (float)requiredHeight);
			} else {
				_antialiasing._target = nullptr;
			}
		} else {
			_antialiasing._target = nullptr;
		}

		// Y down like the screen - a render target is top-down as well (see RhiFwd.h)
		_camera.SetOrthoProjection(0.0f, static_cast<float>(width), 0.0f, static_cast<float>(height));
		_camera.SetView(0, 0, 0, 1);

		if (_view == nullptr) {
			_node = std::make_unique<SceneNode>();
			_node->SetVisitOrderState(SceneNode::VisitOrderState::Disabled);

			_target = std::make_unique<Texture>(nullptr, targetFormat, textureWidth, textureHeight);
			_view = std::make_unique<Viewport>(_target.get(), Viewport::DepthStencilFormat::None);
			_view->SetRootNode(_node.get());
			_view->SetCamera(&_camera);
			_view->SetClearMode(Viewport::ClearMode::Never);
		} else {
			_view->RemoveAllTextures();
			_target->Init(nullptr, targetFormat, textureWidth, textureHeight);
			_view->SetTexture(_target.get());
		}
		_target->SetMinFiltering(linearResolve ? SamplerFilter::Linear : SamplerFilter::Nearest);
		_target->SetMagFiltering(linearResolve ? SamplerFilter::Linear : SamplerFilter::Nearest);
		_target->SetWrap(SamplerWrapping::ClampToEdge);
		// The compose target is drawn into and read every frame, so worth fast memory where the backend has it (the HUD
		// overlay is cheap and stays out of the way)
		_target->SetPreferFastMemory(!overlay);

		// The overlay layer is only partially covered by the HUD, so unlike the scene (which is fully repainted every
		// frame and uses ClearMode::Never) it must be cleared to fully transparent each frame
		if (overlay) {
			_view->SetClearMode(Viewport::ClearMode::EveryFrame);
			_view->SetClearColor(0.0f, 0.0f, 0.0f, 0.0f);
		}

		if (_antialiasing._target != nullptr) {
			_antialiasing._camera.SetOrthoProjection(0.0f, _targetSize.X, 0.0f, _targetSize.Y);
			_antialiasing._camera.SetView(0, 0, 0, 1);

			_antialiasing._view = std::make_unique<Viewport>(_antialiasing._target.get(), Viewport::DepthStencilFormat::None);
			_antialiasing._view->SetRootNode(this);
			_antialiasing._view->SetCamera(&_antialiasing._camera);
			//_antialiasing._view->setClearMode(Viewport::ClearMode::Never);
			if (overlay) {
				// The overlay is composited onto it, so it starts transparent
				_antialiasing._view->SetClearColor(0.0f, 0.0f, 0.0f, 0.0f);
			}

			SceneNode& rootNode = theApplication().GetRootNode();
			_antialiasing.SetParent(&rootNode);
			SetParent(nullptr);

			if (_antialiasing._renderCommand.GetMaterial().SetShader(ContentResolver::Get().GetShader(overlay ? PrecompiledShader::AntialiasingOverlay : PrecompiledShader::Antialiasing))) {
				_antialiasing._renderCommand.GetMaterial().ReserveUniformsDataMemory();
				_antialiasing._renderCommand.GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
				// Required to reset render command properly
				_antialiasing._renderCommand.SetTransformation(_antialiasing._renderCommand.GetTransformation());

				auto* textureUniform = _antialiasing._renderCommand.GetMaterial().Uniform(Material::TextureUniformName);
				if (textureUniform && textureUniform->GetIntValue(0) != 0) {
					textureUniform->SetIntValue(0); // GL_TEXTURE0
				}
			}
			if (overlay) {
				// Composited over the scene as the overlay itself is, see below
				_antialiasing._renderCommand.GetMaterial().SetBlendingEnabled(true);
				_antialiasing._renderCommand.GetMaterial().SetBlendingFactors(BlendingFactor::One, BlendingFactor::OneMinusSrcAlpha);
				_antialiasing._renderCommand.SetLayer(OverlayCompositeLayer);
			}
		} else {
			_antialiasing._view = nullptr;

			SceneNode& rootNode = theApplication().GetRootNode();
			_antialiasing.SetParent(nullptr);
			SetParent(&rootNode);
		}

		// Prepare render command
#if !defined(DISABLE_RESCALE_SHADERS)
		_resizeReadsOverlay = false;
		if ((overlay && !overlayRescaled) || nativeOutput || inputIsRescaled) {
			// An overlay in the scene buffer is rescaled with the scene, a view of the size of the window needs nothing
			_resizeShader = nullptr;
		} else {
			auto& resolver = ContentResolver::Get();
			// An overlay over a scene of another size gets the variants that keep its coverage, CleanEdge keeps it by itself
			const auto pick = [&resolver, overlay](PrecompiledShader shader, PrecompiledShader overlayShader) {
				return resolver.GetShader(overlay ? overlayShader : shader);
			};
			const RescaleMode rescaleMode = (PreferencesCache::ActiveRescaleMode & RescaleMode::TypeMask);
			// A whole-picture one can't show such an overlay alone without seams, the scene pass does (SetOverlayInput())
			const auto pickWhole = [&](PrecompiledShader shader) -> Shader* {
				if (overlay) {
					return nullptr;
				}
				_resizeReadsOverlay = (_overlayInput != nullptr);
				return resolver.GetShader(_resizeReadsOverlay ? GetWholePictureOverlayShader(rescaleMode) : shader);
			};
			switch (rescaleMode) {
				case RescaleMode::HQ2x: _resizeShader = pick(PrecompiledShader::ResizeHQ2x, PrecompiledShader::ResizeHQ2xOverlay); break;
				case RescaleMode::_3xBrz: _resizeShader = pick(PrecompiledShader::Resize3xBrz, PrecompiledShader::Resize3xBrzOverlay); break;
				case RescaleMode::CrtScanlines: _resizeShader = pickWhole(PrecompiledShader::ResizeCrtScanlines); break;
				case RescaleMode::CrtShadowMask: _resizeShader = pickWhole(PrecompiledShader::ResizeCrtShadowMask); break;
				case RescaleMode::CrtApertureGrille: _resizeShader = pickWhole(PrecompiledShader::ResizeCrtApertureGrille); break;
				case RescaleMode::Monochrome: _resizeShader = pickWhole(PrecompiledShader::ResizeMonochrome); break;
				case RescaleMode::Sabr: _resizeShader = pick(PrecompiledShader::ResizeSabr, PrecompiledShader::ResizeSabrOverlay); break;
				case RescaleMode::CleanEdge: _resizeShader = resolver.GetShader(PrecompiledShader::ResizeCleanEdge); break;
				default: _resizeShader = nullptr; break;
			}

			// The CRT of Lottes reads a supersampled scene in the middle of its logical pixels, which is in between the real ones
			const bool betweenPixels = (rescaleMode == RescaleMode::CrtShadowMask || rescaleMode == RescaleMode::CrtApertureGrille);
			if (betweenPixels && _supersample > 1) {
				_target->SetMinFiltering(SamplerFilter::Linear);
				_target->SetMagFiltering(SamplerFilter::Linear);
			}
			if (_resizeReadsOverlay) {
				if (_resizeShader == nullptr) {
					_resizeReadsOverlay = false;
				} else {
					// And an overlay as well; the others read it at the pixels of the screen
					_overlayInput->SetMinFiltering(betweenPixels ? SamplerFilter::Linear : SamplerFilter::Nearest);
					_overlayInput->SetMagFiltering(betweenPixels ? SamplerFilter::Linear : SamplerFilter::Nearest);
				}
			}
		}

		bool shaderChanged = (_resizeShader != nullptr
			? _renderCommand.GetMaterial().SetShader(_resizeShader)
			: _renderCommand.GetMaterial().SetShaderProgramType(Material::ShaderProgramType::Sprite));
#else
		bool shaderChanged = _renderCommand.GetMaterial().SetShaderProgramType(Material::ShaderProgramType::Sprite);
#endif
		if (shaderChanged) {
			_renderCommand.GetMaterial().ReserveUniformsDataMemory();
			_renderCommand.GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
			// Required to reset render command properly
			_renderCommand.SetTransformation(_renderCommand.GetTransformation());

			auto* textureUniform = _renderCommand.GetMaterial().Uniform(Material::TextureUniformName);
			if (textureUniform && textureUniform->GetIntValue(0) != 0) {
				textureUniform->SetIntValue(0); // GL_TEXTURE0
			}
			auto* overlayTextureUniform = _renderCommand.GetMaterial().Uniform("uTextureOverlay");
			if (overlayTextureUniform && overlayTextureUniform->GetIntValue(0) != 1) {
				overlayTextureUniform->SetIntValue(1); // GL_TEXTURE1
			}
		}

		if (overlay) {
			// Composite the overlay over whatever it is drawn onto (the player viewports in the scene buffer). Canvas
			// draws into the overlay texture with the standard SRC_ALPHA/ONE_MINUS_SRC_ALPHA blend over a transparent
			// clear, which leaves the texture's color premultiplied by alpha, so it must be composited with a
			// premultiplied blend (ONE, ONE_MINUS_SRC_ALPHA); this keeps opaque HUD pixels exact (a straight-alpha
			// blend would darken them by the alpha twice). Force it to the top so it is drawn after the viewport
			// composites (which stay at the default layer 0).
			_renderCommand.GetMaterial().SetBlendingEnabled(true);
			_renderCommand.GetMaterial().SetBlendingFactors(BlendingFactor::One, BlendingFactor::OneMinusSrcAlpha);
			_renderCommand.SetLayer(OverlayCompositeLayer);
		}
#endif
	}

	void UpscaleRenderPass::Register()
	{
		_antialiasing.Register();

		Viewport::GetChain().push_back(_view.get());
	}

	void UpscaleRenderPass::Detach()
	{
		_antialiasing.SetParent(nullptr);
		SetParent(nullptr);
	}

	bool UpscaleRenderPass::OnDraw(RenderQueue& renderQueue)
	{
#if !defined(RHI_CAP_POSTPROCESSING)
		// The direct tier draws the scene straight into the screen framebuffer, so there is no target to blit
		return false;
#else
		auto instanceBlock = _renderCommand.GetMaterial().UniformBlock(Material::InstanceBlockName);
#if !defined(DISABLE_RESCALE_SHADERS)
		if (_resizeShader != nullptr) {
			// TexRectUniformName is reused for the input size that the shader derives its sample offsets and its pattern
			// from. It's the logical size, so the effect is the same also when the scene is supersampled.
			instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue((float)_logicalSize.X, (float)_logicalSize.Y, 0.0f, 0.0f);
		} else
#endif
		{
			instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(1.0f, 0.0f, 1.0f, 0.0f);
		}

		instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatVector(_targetSize.Data());
		instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(Colorf::White.Data());

		_renderCommand.GetMaterial().SetTexture(0, *_target);
		if (_resizeReadsOverlay && _overlayInput != nullptr) {
			_renderCommand.GetMaterial().SetTexture(1, *_overlayInput);
		} else {
			_renderCommand.GetMaterial().SetTexture(1, nullptr);
		}

		renderQueue.AddCommand(&_renderCommand);

		return true;
#endif
	}

	UpscaleRenderPass::AntialiasingSubpass::AntialiasingSubpass()
	{
		SetVisitOrderState(SceneNode::VisitOrderState::Disabled);
	}

	void UpscaleRenderPass::AntialiasingSubpass::Register()
	{
		if (_view != nullptr) {
			Viewport::GetChain().push_back(_view.get());
		}
	}

	bool UpscaleRenderPass::AntialiasingSubpass::OnDraw(RenderQueue& renderQueue)
	{
		Vector2i size = _target->GetSize();
		auto instanceBlock = _renderCommand.GetMaterial().UniformBlock(Material::InstanceBlockName);
		instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue((float)size.X, (float)size.Y, 0.0f, 0.0f);
		instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatVector(_targetSize.Data());
		instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(Colorf::White.Data());

		_renderCommand.GetMaterial().SetTexture(0, *_target);

		renderQueue.AddCommand(&_renderCommand);

		return true;
	}

	UpscaleRenderPassWithClipping::UpscaleRenderPassWithClipping()
		: UpscaleRenderPass()
	{
	}

	void UpscaleRenderPassWithClipping::Initialize(std::int32_t width, std::int32_t height, std::int32_t targetWidth, std::int32_t targetHeight, std::int32_t supersample, bool overlay, bool nativeOutput)
	{
#if defined(RHI_CAP_POSTPROCESSING)
		if (_clippedView != nullptr) {
			_clippedView->RemoveAllTextures();
		}
		if (_overlayView != nullptr) {
			_overlayView->RemoveAllTextures();
		}
#endif

		UpscaleRenderPass::Initialize(width, height, targetWidth, targetHeight, supersample, overlay, nativeOutput);

#if !defined(RHI_CAP_POSTPROCESSING)
		// Direct tier: the clipped and overlay layers are textureless viewports rendering directly into the
		// screen framebuffer (like the base scene view), so they carry no FBO target
		if (_clippedView == nullptr) {
			_clippedNode = std::make_unique<SceneNode>();
			_clippedNode->SetVisitOrderState(SceneNode::VisitOrderState::Disabled);

			_clippedView = std::make_unique<Viewport>();
			_clippedView->SetRootNode(_clippedNode.get());
			_clippedView->SetCamera(&_camera);
			_clippedView->SetClearMode(Viewport::ClearMode::Never);
		}
		_clippedView->SetViewportRect(Recti(0, 0, width, height));

		if (_overlayView == nullptr) {
			_overlayNode = std::make_unique<SceneNode>();
			_overlayNode->SetVisitOrderState(SceneNode::VisitOrderState::Disabled);

			_overlayView = std::make_unique<Viewport>();
			_overlayView->SetRootNode(_overlayNode.get());
			_overlayView->SetCamera(&_camera);
			_overlayView->SetClearMode(Viewport::ClearMode::Never);
		}
		_overlayView->SetViewportRect(Recti(0, 0, width, height));
#else
		if (_clippedView == nullptr) {
			_clippedNode = std::make_unique<SceneNode>();
			_clippedNode->SetVisitOrderState(SceneNode::VisitOrderState::Disabled);

			_clippedView = std::make_unique<Viewport>(_target.get(), Viewport::DepthStencilFormat::None);
			_clippedView->SetRootNode(_clippedNode.get());
			_clippedView->SetCamera(&_camera);
			_clippedView->SetClearMode(Viewport::ClearMode::Never);
		} else {
			_clippedView->SetTexture(_target.get());
		}

		if (_overlayView == nullptr) {
			_overlayNode = std::make_unique<SceneNode>();
			_overlayNode->SetVisitOrderState(SceneNode::VisitOrderState::Disabled);

			_overlayView = std::make_unique<Viewport>(_target.get(), Viewport::DepthStencilFormat::None);
			_overlayView->SetRootNode(_overlayNode.get());
			_overlayView->SetCamera(&_camera);
			_overlayView->SetClearMode(Viewport::ClearMode::Never);
		} else {
			_overlayView->SetTexture(_target.get());
		}
#endif
	}

	void UpscaleRenderPassWithClipping::Register()
	{
		_antialiasing.Register();

		auto& chain = Viewport::GetChain();
		chain.push_back(_overlayView.get());
		chain.push_back(_clippedView.get());
		chain.push_back(_view.get());
	}
}