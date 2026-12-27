#include "Viewport.h"
#include "../Base/Algorithms.h"
#include "RenderQueue.h"
#include "RenderResources.h"
#include "../Application.h"
#include "../IAppEventHandler.h"
#include "DrawableNode.h"
#include "Camera.h"
#include "RHI/Rhi.h"
#include "Texture.h"
#include "../ServiceLocator.h"
#include "../tracy.h"
#include "../../Main.h"

#if defined(WITH_QT5)
#	include "Qt5GfxDevice.h"
#endif

namespace nCine
{
	SmallVector<Viewport*> Viewport::_chain;

	Viewport::Viewport(const char* name, Texture* texture, DepthStencilFormat depthStencilFormat)
		: _type(Type::NoTexture), _width(0), _height(0), _viewportRect(0, 0, 0, 0), _scissorRect(0, 0, 0, 0),
			_depthStencilFormat(DepthStencilFormat::None), _lastFrameCleared(0), _clearMode(ClearMode::EveryFrame),
			_clearColor(Colorf::Black), _fbo(nullptr), _rootNode(nullptr),
			_camera(nullptr), _stateBits(0), _numColorAttachments(0)
	{
		for (std::uint32_t i = 0; i < MaxNumTextures; i++) {
			_textures[i] = nullptr;
		}

		if (texture != nullptr) {
			const bool texAdded = SetTexture(texture);
			if (texAdded) {
				_fbo->SetObjectLabel(name);
				if (depthStencilFormat != DepthStencilFormat::None) {
					const bool depthStencilAdded = SetDepthStencilFormat(depthStencilFormat);
					if (!depthStencilAdded) {
						SetTexture(nullptr);
					}
				}
			}
		}
	}

	Viewport::Viewport(Texture* texture, DepthStencilFormat depthStencilFormat)
		: Viewport(nullptr, texture, depthStencilFormat)
	{
	}

	Viewport::Viewport(const char* name, Texture* texture)
		: Viewport(name, texture, DepthStencilFormat::None)
	{
	}

	Viewport::Viewport(Texture* texture)
		: Viewport(nullptr, texture, DepthStencilFormat::None)
	{
	}

	Viewport::Viewport()
		: Viewport(nullptr, nullptr, DepthStencilFormat::None)
	{
	}

	Viewport::~Viewport()
	{
		// A destroyed viewport must never stay registered - the next ScreenViewport::Update() would call
		// into its freed memory. The handler-swap code clears the chain around viewport teardown, but the
		// swap order legitimately destroys the outgoing handler's viewports one line before the clear
		// (see GameEventHandler::SetStateHandler), so this unregisters silently instead of asserting.
		for (auto it = _chain.begin(); it != _chain.end();) {
			if (*it == this) {
				it = _chain.erase(it);
			} else {
				++it;
			}
		}

		if (RenderResources::_currentViewport == this) {
			RenderResources::_currentViewport = nullptr;
		}

#if defined(RHI_CAP_POSTPROCESSING)
		// Neither side of a split may be left pointing at the other one
		RemoveSplitPasses();
		if (_splitOwner != nullptr) {
			// The slot stays, the bits of the other passes don't change
			for (Viewport*& pass : _splitOwner->_splitPasses) {
				if (pass == this) {
					pass = nullptr;
				}
			}
		}
#endif
	}

#if defined(RHI_CAP_POSTPROCESSING)
	std::uint32_t Viewport::AddSplitPass(Viewport* pass)
	{
		DEATH_ASSERT(pass != nullptr && pass != this && pass->_type == Type::WithTexture && pass->_splitOwner == nullptr &&
			_splitPasses.size() < MaxSplitPasses, "Invalid split pass", 0);
		pass->_splitOwner = this;
		_splitPasses.push_back(pass);
		return (1u << (_splitPasses.size() - 1));
	}

	void Viewport::RequestSplitAtKey(std::uint32_t sortKey, std::uint32_t passes)
	{
		if (passes == 0 || sortKey == RenderQueue::NoSplitKey) {
			return;
		}
		std::size_t i = 0;
		while (i < _splitLayers.size() && _splitLayers[i] < sortKey) {
			i++;
		}
		if (i < _splitLayers.size() && _splitLayers[i] == sortKey) {
			_splitLayerPasses[i] |= passes;
		} else {
			_splitLayers.insert(_splitLayers.begin() + i, sortKey);
			_splitLayerPasses.insert(_splitLayerPasses.begin() + i, passes);
		}
	}

	void Viewport::RemoveSplitPasses()
	{
		for (Viewport* pass : _splitPasses) {
			if (pass != nullptr) {
				pass->_splitOwner = nullptr;
			}
		}
		_splitPasses.clear();
	}
#endif

	/** @note Adding more textures enables the use of multiple render targets (MRTs) */
	bool Viewport::SetTexture(std::uint32_t index, Texture* texture)
	{
		if (_type == Type::Screen) {
			return false;
		}

		if (_type != Type::NoTexture) {
			static const std::int32_t MaxColorAttachments = theServiceLocator().GetRhiCapabilities().GetValue(RHI::IRhiCapabilities::IntValues::MaxColorAttachments);
			const bool indexOutOfRange = (index >= std::uint32_t(MaxColorAttachments) || index >= MaxNumTextures);
			const bool widthDiffers = texture != nullptr && (_width > 0 && texture->GetWidth() != _width);
			const bool heightDiffers = texture != nullptr && (_height > 0 && texture->GetHeight() != _height);
			if (indexOutOfRange || _textures[index] == texture || widthDiffers || heightDiffers)
				return false;
		}

		bool result = false;
		if (texture != nullptr) {
			// Adding a new texture
			if (_fbo == nullptr) {
				_fbo = std::make_unique<RHI::RenderTarget>();
			}

			_fbo->AttachColorTexture(*texture->_rhiTexture, index);
			const bool isStatusComplete = _fbo->IsStatusComplete();
			if (isStatusComplete) {
				_type = Type::WithTexture;
				_textures[index] = texture;
				_numColorAttachments++;

				if (_width == 0 || _height == 0) {
					_width = texture->GetWidth();
					_height = texture->GetHeight();
					_viewportRect.Set(0, 0, _width, _height);
				}
			}
			result = isStatusComplete;
		} else {
			// Remove an existing texture
			if (_fbo != nullptr) {
				_fbo->DetachColorTexture(index);
				_textures[index] = nullptr;
				_numColorAttachments--;

				if (_numColorAttachments == 0) {
					// Removing the depth/stencil render target
					if (_depthStencilFormat != DepthStencilFormat::None) {
						_fbo->DetachDepthStencil(_depthStencilFormat);
						_depthStencilFormat = Viewport::DepthStencilFormat::None;
					}

					_type = Type::NoTexture;
					_width = 0;
					_height = 0;
				}
			}
			result = true;
		}

		return result;
	}

	/** @note Specifying `DepthStencilFormat::None` removes the depth and stencil renderbuffer of the viewport's FBO */
	bool Viewport::SetDepthStencilFormat(DepthStencilFormat depthStencilFormat)
	{
		if (_depthStencilFormat == depthStencilFormat || _type == Type::NoTexture)
			return false;

		bool result = false;
		if (depthStencilFormat != Viewport::DepthStencilFormat::None) {
			// Adding a depth/stencil render target
			if (_fbo == nullptr) {
				_fbo = std::make_unique<RHI::RenderTarget>();
			}
			if (_depthStencilFormat != Viewport::DepthStencilFormat::None) {
				_fbo->DetachDepthStencil(_depthStencilFormat);
			}
			_fbo->AttachDepthStencil(depthStencilFormat, _width, _height);

			const bool isStatusComplete = _fbo->IsStatusComplete();
			if (isStatusComplete) {
				_depthStencilFormat = depthStencilFormat;
			}
			result = isStatusComplete;
		} else {
			// Removing the depth/stencil render target
			if (_fbo != nullptr) {
				_fbo->DetachDepthStencil(_depthStencilFormat);
				_depthStencilFormat = Viewport::DepthStencilFormat::None;
			}

			result = true;
		}

		return result;
	}

	bool Viewport::RemoveAllTextures()
	{
		if (_type == Type::Screen) {
			return false;
		}

		if (_fbo != nullptr) {
			for (std::uint32_t i = 0; i < MaxNumTextures; i++) {
				if (_textures[i] != nullptr) {
					_fbo->DetachColorTexture(i);
					_textures[i] = nullptr;
				}
			}
			_numColorAttachments = 0;

			if (_depthStencilFormat != DepthStencilFormat::None) {
				_fbo->DetachDepthStencil(_depthStencilFormat);
				_depthStencilFormat = DepthStencilFormat::None;
			}
		}

		_type = Type::NoTexture;
		_width = 0;
		_height = 0;
		return true;
	}

	Texture* Viewport::GetTexture(std::uint32_t index)
	{
		DEATH_ASSERT(index < MaxNumTextures);

		Texture* texture = nullptr;
		if (index < MaxNumTextures) {
			texture = _textures[index];
		}

		return texture;
	}

	void Viewport::SetRenderTargetLabel(const char* label)
	{
		if (_fbo != nullptr) {
			_fbo->SetObjectLabel(label);
		}
	}

	void Viewport::CalculateCullingRect()
	{
		ZoneScopedC(0x81A861);

		const std::int32_t width = (_width != 0 ? _width : _viewportRect.W);
		const std::int32_t height = (_height != 0 ? _height : _viewportRect.H);

		const Camera* vieportCamera = (_camera != nullptr ? _camera : RenderResources::GetCurrentCamera());
		Camera::ProjectionValues projValues = vieportCamera->GetProjectionValues();
		if (projValues.Top > projValues.Bottom) std::swap(projValues.Top, projValues.Bottom);

		const float projWidth = projValues.Right - projValues.Left;
		const float projHeight = projValues.Bottom - projValues.Top;
		_cullingRect.Set(projValues.Left, projValues.Top, projWidth, projHeight);

		const bool scissorRectNonZeroArea = (_scissorRect.W > 0 && _scissorRect.H > 0);
		if (scissorRectNonZeroArea) {
			Rectf scissorRectFloat(float(_scissorRect.X), float(_scissorRect.Y), float(_scissorRect.W), float(_scissorRect.H));

			const bool viewportRectNonZeroArea = (_viewportRect.W > 0 && _viewportRect.H > 0);
			if (viewportRectNonZeroArea) {
				scissorRectFloat.X -= _viewportRect.X;
				scissorRectFloat.Y -= _viewportRect.Y;

				const float viewportWidthRatio = width / float(_viewportRect.W);
				const float viewportHeightRatio = height / float(_viewportRect.H);
				scissorRectFloat.X *= viewportWidthRatio;
				scissorRectFloat.Y *= viewportHeightRatio;
				scissorRectFloat.W *= viewportWidthRatio;
				scissorRectFloat.H *= viewportHeightRatio;
			}

			scissorRectFloat.X = (scissorRectFloat.X * projWidth / float(width)) + projValues.Left;
			scissorRectFloat.Y = (scissorRectFloat.Y * projHeight / float(height)) + projValues.Top;
			scissorRectFloat.W *= projWidth / float(width);
			scissorRectFloat.H *= projHeight / float(height);

			_cullingRect.Intersect(scissorRectFloat);
		}

		const Camera::ViewValues viewValues = vieportCamera->GetViewValues();
		if (viewValues.Scale != 0.0f && viewValues.Scale != 1.0f) {
			const float invScale = 1.0f / viewValues.Scale;
			_cullingRect.X = (_cullingRect.X + viewValues.Position.X) * invScale;
			_cullingRect.Y = (_cullingRect.Y + viewValues.Position.Y) * invScale;
			_cullingRect.W *= invScale;
			_cullingRect.H *= invScale;
		} else {
			_cullingRect.X += viewValues.Position.X;
			_cullingRect.Y += viewValues.Position.Y;
		}

		if (viewValues.Rotation > SceneNode::MinRotation || viewValues.Rotation < -SceneNode::MinRotation) {
			float sinRot, cosRot;
			sincosApprox(-viewValues.Rotation, sinRot, cosRot);
			const float rotatedWidth = fabsf(_cullingRect.W * cosRot) + fabsf(_cullingRect.H * sinRot);
			const float rotatedHeight = fabsf(_cullingRect.W * sinRot) + fabsf(_cullingRect.H * cosRot);

			const Vector2f center = _cullingRect.Center();
			// Using the inverse rotation angle
			const float rotatedX = cosRot * (center.X) + sinRot * (center.Y);
			const float rotatedY = -sinRot * (center.X) + cosRot * (center.Y);

			_cullingRect = Rectf::FromCenterSize(rotatedX, rotatedY, rotatedWidth, rotatedHeight);
		}
	}

	void Viewport::Update()
	{
		RenderResources::SetCurrentViewport(this);
		RenderResources::SetCurrentCamera(_camera);

		if (_rootNode != nullptr) {
			ZoneScopedC(0x81A861);
			if (_rootNode->GetLastFrameUpdated() < theApplication().GetFrameCount()) {
				_rootNode->OnUpdate(theApplication().GetTimeMult());
			}
			// AABBs should update after nodes have been transformed
			UpdateCulling(_rootNode);
		}

		_stateBits.set(StateBitPositions::UpdatedBit);
	}

	void Viewport::Visit()
	{
		RenderResources::SetCurrentViewport(this);

		CalculateCullingRect();

		if (_rootNode != nullptr) {
			ZoneScopedC(0x81A861);
			std::uint32_t visitOrderIndex = 0;
			_rootNode->OnVisit(_renderQueue, visitOrderIndex);
		}

		_stateBits.set(StateBitPositions::VisitedBit);
	}

	void Viewport::SortAndCommitQueue()
	{
		RenderResources::SetCurrentViewport(this);

		if (!_renderQueue.IsEmpty()) {
			ZoneScopedC(0x81A861);
#if defined(RHI_CAP_POSTPROCESSING)
			// The split was requested while the scene was visited, which is over by now
			_renderQueue.SortAndCommit(IsSplit() ? ArrayView<const std::uint32_t>(_splitLayers) : ArrayView<const std::uint32_t>());
#else
			_renderQueue.SortAndCommit();
#endif
		}

		_stateBits.set(StateBitPositions::CommittedBit);
	}

	void Viewport::Draw(std::uint32_t nextIndex)
	{
		Viewport* nextViewport = (nextIndex < _chain.size()) ? _chain[nextIndex] : nullptr;
		FATAL_ASSERT(nextViewport == nullptr || nextViewport->_type != Type::Screen);

		if (nextViewport && nextViewport->_type == Type::WithTexture) {
			nextViewport->Draw(nextIndex + 1);
		}

#if defined(RHI_CAP_POSTPROCESSING)
		if (_splitOwner != nullptr) {
			// Drawn by the viewport it is a split pass of, in the middle of that one's queue (see AddSplitPass())
			return;
		}
#endif

		DrawContents(nextViewport, nextIndex);
	}

	void Viewport::DrawContents(Viewport* nextViewport, std::uint32_t nextIndex)
	{
		ZoneScopedC(0x81A861);
#if defined(DEATH_DEBUG)
		// TODO: RHI::Debug
		/*char debugString[128];
		std::size_t length;
		if (_type == Type::Screen) {
			length = formatInto(debugString, "Draw screen viewport (0x{:x})", std::uintptr_t(this));
		} else if (_type == Type::WithTexture && _textures[0]->name() != nullptr) {
			length = formatInto(debugString, "Draw viewport \"{}\" (0x{:x})", _textures[0]->name(), std::uintptr_t(this));
		} else {
			length = formatInto(debugString, "Draw viewport (0x{:x})", std::uintptr_t(this));
		}
		RHI::Debug::ScopedGroup scoped({ debugString, length });*/
#endif

#if defined(RHI_RENDER_TARGETS_BOTTOM_UP)
		if (_type == Type::Screen) {
			// The rectangles of a pass onto the screen are converted against the height of the default framebuffer,
			// which this viewport spans - kept up to date here rather than from every backend's resize path
			RHI::Device::SetScreenHeight(_height);
		}
#endif

		RenderResources::SetCurrentViewport(this);
		{
			ZoneScopedNC("OnDrawViewport", 0x81A861);
			theApplication()._appEventHandler->OnDrawViewport(*this);
			//LOGD("IAppEventHandler::OnDrawViewport() invoked with viewport 0x{:x}", std::uintptr_t(this));
		}

		if (_type == Type::WithTexture) {
			_fbo->BindDraw();
			_fbo->SetDrawBuffers(_numColorAttachments);
			// Also covers the viewports without a texture that draw next, they render into this one's
			RenderResources::_renderTargetBound = true;
		}

		if (_type == Type::Screen || _type == Type::WithTexture) {
			const unsigned long int numFrames = theApplication().GetFrameCount();
			if ((_lastFrameCleared < numFrames && (_clearMode == ClearMode::EveryFrame || _clearMode == ClearMode::ThisFrameOnly)) ||
				 _clearMode == ClearMode::EveryDraw) {
				const Colorf previousClearColor = RHI::Device::GetClearColor();
				RHI::Device::SetClearColor(_clearColor);

				switch (_depthStencilFormat) {
					default:
					case DepthStencilFormat::Depth24_Stencil8:
						RHI::Device::Clear(ClearFlags::Color | ClearFlags::Depth | ClearFlags::Stencil);
						break;
					case DepthStencilFormat::Depth24:
					case DepthStencilFormat::Depth16:
						RHI::Device::Clear(ClearFlags::Color | ClearFlags::Depth);
						break;
					case DepthStencilFormat::None:
						RHI::Device::Clear(ClearFlags::Color);
						break;
				}
				_lastFrameCleared = numFrames;

				RHI::Device::SetClearColor(previousClearColor);
			}
		}

		// This allows for sub-viewports that only change the camera and the OpenGL viewport
		if (nextViewport && nextViewport->_type == Type::NoTexture) {
			const bool viewportRectNonZeroArea = (nextViewport->_viewportRect.W > 0 && nextViewport->_viewportRect.H > 0);
			if (!viewportRectNonZeroArea)
				nextViewport->_viewportRect = _viewportRect;
			nextViewport->_clearMode = ClearMode::Never;

			nextViewport->Draw(nextIndex + 1);
		}

		RenderResources::SetCurrentCamera(_camera);
		RenderResources::UpdateCameraUniforms();

		if (!_renderQueue.IsEmpty()) {
			const bool viewportRectNonZeroArea = (_viewportRect.W > 0 && _viewportRect.H > 0);
			const Recti previousViewport = RHI::Device::GetViewport();
			if (viewportRectNonZeroArea) {
				RHI::Device::SetViewport(_viewportRect);
			}

			const bool scissorRectNonZeroArea = (_scissorRect.W > 0 && _scissorRect.H > 0);
			RHI::Device::ScissorState scissorState = RHI::Device::GetScissorState();
			if (scissorRectNonZeroArea) {
				RHI::Device::SetScissor(_scissorRect);
			}

#if defined(RHI_CAP_POSTPROCESSING)
			if (IsSplit()) {
				// The passes are held back until a part with something to draw comes, the scene stays the same until then,
				// so the passes of all the splits in between are drawn at once and those with nothing after them not at all.
				// Up to date are the passes whose images are of the scene as it is now, they aren't drawn again until it changes.
				RenderQueue::Part part = _renderQueue.StartPart();
				std::uint32_t pending = 0, upToDate = 0;
				for (std::size_t i = 0; i <= _splitLayers.size(); i++) {
					part = _renderQueue.NextPart(part, i < _splitLayers.size() ? _splitLayers[i] : RenderQueue::NoSplitKey);
					if (!part.IsEmpty()) {
						if (pending != 0) {
							DrawSplitPasses(pending);
							pending = 0;
						}
						_renderQueue.Draw(part);
						upToDate = 0;
					}
					if (i < _splitLayers.size()) {
						const std::uint32_t passes = (_splitLayerPasses[i] & ~upToDate);
						pending |= passes;
						upToDate |= passes;
					}
				}
			} else
#else
			// Only the chain is at the logical resolution, the rest is laid out in the pixels of the window
			if (_type == Type::Screen) {
				RHI::Device::BeginWindowPass(_width, _height);
				_renderQueue.Draw();
				RHI::Device::EndWindowPass();
			} else
#endif
			{
				_renderQueue.Draw();
			}

			if (scissorRectNonZeroArea) {
				RHI::Device::SetScissorState(scissorState);
			}
			if (viewportRectNonZeroArea) {
				RHI::Device::SetViewport(previousViewport);
			}
		}

		if (_type == Type::WithTexture && _depthStencilFormat != DepthStencilFormat::None &&
			!theApplication().GetAppConfiguration().WithGlDebugContext) {
			_fbo->InvalidateDepthStencil(_depthStencilFormat);
		}

		if (_clearMode == ClearMode::ThisFrameOnly) {
			_clearMode = ClearMode::Never;
		} else if (_clearMode == ClearMode::NextFrameOnly) {
			_clearMode = ClearMode::ThisFrameOnly;
		}

		if (_type == Type::WithTexture) {
#if defined(WITH_QT5)
			Qt5GfxDevice& gfxDevice = static_cast<Qt5GfxDevice&>(theApplication().gfxDevice());
			gfxDevice.bindDefaultDrawFramebufferObject();
#	if defined(RHI_RENDER_TARGETS_BOTTOM_UP)
			// What UnbindDraw() would have told the device
			RHI::Device::SetRenderTargetBound(false);
#	endif
#else
			RHI::RenderTarget::UnbindDraw();
#endif
			// Every viewport that renders into a texture is drawn before the one it feeds binds its own, so the
			// screen is what is bound now
			RenderResources::_renderTargetBound = false;
		}

#if defined(RHI_CAP_POSTPROCESSING)
		// A split lasts only for the frame it was requested in
		_splitLayers.clear();
		_splitLayerPasses.clear();
#endif
	}

#if defined(RHI_CAP_POSTPROCESSING)
	bool Viewport::IsSplit() const
	{
		return (!_splitLayers.empty() && !_splitPasses.empty() && _type == Type::WithTexture);
	}

	void Viewport::DrawSplitPasses(std::uint32_t passes)
	{
		ZoneScopedNC("Split passes", 0x81A861);

		// Each pass binds its own target, which is what lets it sample this one's texture, and leaves the screen
		// bound when it's done - it never draws the chain after it, that already happened (see Draw())
		for (std::size_t i = 0; i < _splitPasses.size(); i++) {
			if ((passes & (1u << i)) != 0 && _splitPasses[i] != nullptr) {
				_splitPasses[i]->DrawContents(nullptr, 0);
			}
		}

		// Back to what the first part of the queue was drawn with. The target is bound without clearing, so the
		// second part is drawn over the first one.
		RenderResources::SetCurrentViewport(this);
		_fbo->BindDraw();
		_fbo->SetDrawBuffers(_numColorAttachments);
		RenderResources::_renderTargetBound = true;
		if (_viewportRect.W > 0 && _viewportRect.H > 0) {
			RHI::Device::SetViewport(_viewportRect);
		}
		if (_scissorRect.W > 0 && _scissorRect.H > 0) {
			RHI::Device::SetScissor(_scissorRect);
		}
		RenderResources::SetCurrentCamera(_camera);
		RenderResources::UpdateCameraUniforms();
	}
#endif

	void Viewport::UpdateCulling(SceneNode* node)
	{
		for (SceneNode* child : node->GetChildren()) {
			UpdateCulling(child);
		}

		if (node->GetType() != Object::ObjectType::SceneNode &&
			node->GetType() != Object::ObjectType::ParticleSystem) {
			DrawableNode* drawable = static_cast<DrawableNode*>(node);
			drawable->UpdateCulling();
		}
	}
}
