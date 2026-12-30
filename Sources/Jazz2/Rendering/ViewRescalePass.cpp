#include "ViewRescalePass.h"

#if defined(WITH_DYNAMIC_SPLITSCREEN)

#include "UpscaleRenderPass.h"

#include "../../nCine/Graphics/RenderQueue.h"
#include "../../nCine/Graphics/Shader.h"

#include <algorithm>
#include <cmath>

namespace Jazz2::Rendering
{
	ViewRescalePass::ViewRescalePass()
		: _source(nullptr)
	{
		SetVisitOrderState(SceneNode::VisitOrderState::Disabled);
	}

	void ViewRescalePass::Initialize(Texture* source)
	{
		_source = source;
		_view = nullptr;
		_target = nullptr;
		_renderCommand.SetScissor(Recti());
		InitializeCommand();
	}

	void ViewRescalePass::Initialize(Texture* source, Vector2i size, Vector2i pixelSize)
	{
		_source = source;
		if (_view == nullptr) {
			_target = std::make_unique<Texture>(nullptr, Texture::ColorTargetFormat, pixelSize.X, pixelSize.Y);
			_view = std::make_unique<Viewport>(_target.get(), Viewport::DepthStencilFormat::None);
			_view->SetRootNode(this);
			_view->SetCamera(&_camera);
			_view->SetClearMode(Viewport::ClearMode::Never);
		} else {
			_view->RemoveAllTextures();
			_target->Init(nullptr, Texture::ColorTargetFormat, pixelSize.X, pixelSize.Y);
			_view->SetTexture(_target.get());
		}
		// Shown at the same size
		_target->SetMinFiltering(SamplerFilter::Nearest);
		_target->SetMagFiltering(SamplerFilter::Nearest);
		_target->SetWrap(SamplerWrapping::ClampToEdge);

		_camera.SetOrthoProjection(0.0f, (float)size.X, 0.0f, (float)size.Y);
		_camera.SetView(0.0f, 0.0f, 0.0f, 1.0f);
		InitializeCommand();
	}

	void ViewRescalePass::InitializeCommand()
	{
		Shader* shader = UpscaleRenderPass::GetEdgeRescaleShader();
		if (shader != nullptr && _renderCommand.GetMaterial().SetShader(shader)) {
			_renderCommand.GetMaterial().ReserveUniformsDataMemory();
			_renderCommand.GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);

			auto* textureUniform = _renderCommand.GetMaterial().Uniform(Material::TextureUniformName);
			if (textureUniform != nullptr && textureUniform->GetIntValue(0) != 0) {
				textureUniform->SetIntValue(0); // GL_TEXTURE0
			}
		}
	}

	void ViewRescalePass::Register()
	{
		if (_view != nullptr) {
			Viewport::GetChain().push_back(_view.get());
		}
	}

	void ViewRescalePass::SetVisiblePart(const Rectf& part)
	{
		const Vector2i size = _target->GetSize();
		const std::int32_t left = std::clamp((std::int32_t)std::floor(part.X * size.X), 0, size.X - 1);
		const std::int32_t top = std::clamp((std::int32_t)std::floor(part.Y * size.Y), 0, size.Y - 1);
		const std::int32_t right = std::clamp((std::int32_t)std::ceil((part.X + part.W) * size.X), left + 1, size.X);
		const std::int32_t bottom = std::clamp((std::int32_t)std::ceil((part.Y + part.H) * size.Y), top + 1, size.Y);
		_renderCommand.SetScissor(Recti(left, top, right - left, bottom - top));
	}

	bool ViewRescalePass::OnDraw(RenderQueue& renderQueue)
	{
		const Vector2i size = _source->GetSize();
		auto* instanceBlock = _renderCommand.GetMaterial().UniformBlock(Material::InstanceBlockName);
		// Size of the input the shader derives its sample offsets from
		instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue((float)size.X, (float)size.Y, 0.0f, 0.0f);
		instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(_destination.W, _destination.H);
		instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(Colorf::White.Data());

		_renderCommand.SetTransformation(Matrix4x4f::Translation(_destination.X, _destination.Y, 0.0f));
		_renderCommand.GetMaterial().SetTexture(0, *_source);
		renderQueue.AddCommand(&_renderCommand);
		return true;
	}
}

#endif
