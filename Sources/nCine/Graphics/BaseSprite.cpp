#include "BaseSprite.h"
#include "RenderCommand.h"
#include "../tracy.h"

namespace nCine
{
	BaseSprite::BaseSprite(SceneNode* parent, Texture* texture, float xx, float yy)
		: DrawableNode(parent, xx, yy), _texture(texture), _texRect(0, 0, 0, 0), _flippedX(false), _flippedY(false), _paletteOffset(0.0f)
	{
		_renderCommand.GetMaterial().SetBlendingEnabled(true);
	}

	BaseSprite::BaseSprite(SceneNode* parent, Texture* texture, Vector2f position)
		: BaseSprite(parent, texture, position.X, position.Y)
	{
	}

	void BaseSprite::SetSize(float width, float height)
	{
		// Update anchor points when size changes
		if (_anchorPoint.X != 0.0f) {
			_anchorPoint.X = (_anchorPoint.X / _width) * width;
			_dirtyBits.set(DirtyBitPositions::TransformationBit);
		}
		if (_anchorPoint.Y != 0.0f) {
			_anchorPoint.Y = (_anchorPoint.Y / _height) * height;
			_dirtyBits.set(DirtyBitPositions::TransformationBit);
		}

		_width = width;
		_height = height;
		_dirtyBits.set(DirtyBitPositions::SizeBit);
		_dirtyBits.set(DirtyBitPositions::AabbBit);
	}

	/** @note Setting a texture that is already assigned is equivalent to @ref ResetTexture() */
	void BaseSprite::SetTexture(Texture* texture)
	{
		// Allow self-assignment to take into account the case where the texture stays the same but it loads new data
		TextureHasChanged(texture);
		_texture = texture;
		_dirtyBits.set(DirtyBitPositions::TextureBit);
	}

	/** @note Use this method when the content of the currently assigned texture changes */
	void BaseSprite::ResetTexture()
	{
		TextureHasChanged(_texture);
		_dirtyBits.set(DirtyBitPositions::TextureBit);
	}

	void BaseSprite::SetTexRect(const Recti& rect)
	{
		Recti texRect = rect;
		if (_flippedX) {
			texRect.X += texRect.W;
			texRect.W *= -1;
		}

		if (_flippedY) {
			texRect.Y += texRect.H;
			texRect.H *= -1;
		}

		// Animated sprites set it in every frame, but the frame of the animation changes only in some of them
		const float width = static_cast<float>(rect.W);
		const float height = static_cast<float>(rect.H);
		if (_texRect == texRect && _width == width && _height == height) {
			return;
		}

		_texRect = texRect;
		SetSize(width, height);
		_dirtyBits.set(DirtyBitPositions::TextureBit);
	}

	void BaseSprite::SetFlippedX(bool flippedX)
	{
		if (_flippedX != flippedX) {
			_texRect.X += _texRect.W;
			_texRect.W *= -1;
			_flippedX = flippedX;

			_dirtyBits.set(DirtyBitPositions::TextureBit);
		}
	}

	void BaseSprite::SetFlippedY(bool flippedY)
	{
		if (_flippedY != flippedY) {
			_texRect.Y += _texRect.H;
			_texRect.H *= -1;
			_flippedY = flippedY;

			_dirtyBits.set(DirtyBitPositions::TextureBit);
		}
	}

	BaseSprite::BaseSprite(const BaseSprite& other)
		: DrawableNode(other), _texture(other._texture), _texRect(other._texRect),
			_flippedX(other._flippedX), _flippedY(other._flippedY), _paletteOffset(other._paletteOffset)
	{
	}

	void BaseSprite::SetPaletteOffset(float paletteOffset)
	{
		if (_paletteOffset != paletteOffset) {
			_paletteOffset = paletteOffset;
			// Uploaded together with the sprite size (see updateRenderCommand)
			_dirtyBits.set(DirtyBitPositions::SizeBit);
		}
	}

	void BaseSprite::ShaderHasChanged()
	{
		_renderCommand.GetMaterial().ReserveUniformsDataMemory();
		RHI::UniformCache* textureUniform = _renderCommand.GetMaterial().Uniform(Material::TextureUniformName);
		if (textureUniform != nullptr && textureUniform->GetIntValue(0) != 0) {
			textureUniform->SetIntValue(0); // GL_TEXTURE0
		}

		_dirtyBits.set(DirtyBitPositions::TransformationBit);
		_dirtyBits.set(DirtyBitPositions::ColorBit);
		_dirtyBits.set(DirtyBitPositions::SizeBit);
		_dirtyBits.set(DirtyBitPositions::TextureBit);
		// The node can be already transformed in this frame
		_dirtyBits.set(DirtyBitPositions::TransformationUploadBit);
		_dirtyBits.set(DirtyBitPositions::ColorUploadBit);
	}

	void BaseSprite::UpdateRenderCommand()
	{
		ZoneScopedC(0x81A861);

		// The block members, resolved once per shader change rather than by name on every dirty sprite -
		// an animated actor rewrites its texRect every animation frame, so this is a per-frame path.
		// A material without a shader program has no members to write (all-null placeholders), but the
		// transformation and texture binding below still have to happen.
		static const RenderCommand::InstanceUniforms NullInstanceUniforms{};
		const RenderCommand::InstanceUniforms* instanceUniforms = _renderCommand.GetInstanceUniforms();
		if (instanceUniforms == nullptr) {
			instanceUniforms = &NullInstanceUniforms;
		}

		if (_dirtyBits.test(DirtyBitPositions::TransformationUploadBit)) {
			_renderCommand.SetTransformation(_worldMatrix);
			//_dirtyBits.reset(DirtyBitPositions::TransformationUploadBit);
		}
		if (_dirtyBits.test(DirtyBitPositions::ColorUploadBit)) {
			if (instanceUniforms->Color != nullptr) {
				instanceUniforms->Color->SetFloatVector(GetAbsColor().Data());
			}
			//_dirtyBits.reset(DirtyBitPositions::ColorUploadBit);
		}
		if (_dirtyBits.test(DirtyBitPositions::SizeBit)) {
			if (instanceUniforms->SpriteSize != nullptr) {
				instanceUniforms->SpriteSize->SetFloatValue(_width, _height);
			}
			// Present only in palette shaders (sprite_vs/batched_sprites_vs); null elsewhere
			if (instanceUniforms->PaletteOffset != nullptr) {
				instanceUniforms->PaletteOffset->SetFloatValue(_paletteOffset);
			}
			_dirtyBits.reset(DirtyBitPositions::SizeBit);
		}

		if (_dirtyBits.test(DirtyBitPositions::TextureBit)) {
			if (_texture != nullptr) {
				_renderCommand.GetMaterial().SetTexture(*_texture);

				RHI::UniformCache* texRectUniform = instanceUniforms->TexRect;
				if (texRectUniform != nullptr) {
					const Vector2i texSize = _texture->GetSize();
					const float texScaleX = _texRect.W / float(texSize.X);
					const float texBiasX = _texRect.X / float(texSize.X);
					const float texScaleY = _texRect.H / float(texSize.Y);
					const float texBiasY = _texRect.Y / float(texSize.Y);

					texRectUniform->SetFloatValue(texScaleX, texBiasX, texScaleY, texBiasY);
				}
			} else {
				_renderCommand.GetMaterial().SetTexture(nullptr);
			}

			_dirtyBits.reset(DirtyBitPositions::TextureBit);
		}
	}
}
