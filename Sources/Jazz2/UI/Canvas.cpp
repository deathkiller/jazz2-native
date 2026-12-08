#include "Canvas.h"
#include "../ContentResolver.h"

#include "../../nCine/Graphics/Camera.h"
#include "../../nCine/Graphics/RenderQueue.h"
#include "../../nCine/Graphics/RenderResources.h"
#include "../../nCine/Base/Random.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace Jazz2::UI
{
	// A pooled command may still have textures of an earlier frame, which may be freed since, so every unit a canvas
	// draws with is set - the same textures as before leave the sort key of the material as it was
	static void SetTextureUnits(Material& material, const Texture* texture, const Texture* palette)
	{
		if (texture != nullptr) {
			material.SetTexture(0, *texture);
		} else {
			material.SetTexture(0, nullptr);
		}
		if (palette != nullptr) {
			material.SetTexture(1, *palette);
		} else {
			material.SetTexture(1, nullptr);
		}
		// The copy of the scene a keyed sprite of a level script samples
		material.SetTexture(2, nullptr);
	}

	Canvas::Canvas()
		: AnimTime(0.0f), BatchedDraws(false), _renderCommandsCount(0), _nextVisitOrder(0), _currentRenderQueue(nullptr)
	{
		SetVisitOrderState(SceneNode::VisitOrderState::Disabled);
	}

	void Canvas::OnUpdate(float timeMult)
	{
		SceneNode::OnUpdate(timeMult);

		AnimTime += timeMult * AnimTimeMultiplier;
	}

	bool Canvas::OnDraw(RenderQueue& renderQueue)
	{
		SceneNode::OnDraw(renderQueue);

		_renderCommandsCount = 0;
		// A batch of many rectangles mustn't tie with what other nodes without a visit order draw on its layer
		_nextVisitOrder = (BatchedDraws ? 1 : 0);
		_currentRenderQueue = &renderQueue;

		// The glyph batches start over too, each record remembering how many glyphs it took (see GlyphBatch)
		for (GlyphBatch& glyphBatch : _glyphBatches) {
			glyphBatch.LastCount = glyphBatch.Count;
			glyphBatch.Count = 0;
			glyphBatch.Active = false;
			glyphBatch.StandIn = nullptr;
			glyphBatch.Batch = RenderBatcher::DirectBatch();
			glyphBatch.BatchCommandsUsed = 0;
#if defined(CANVAS_RETAINED_DRAWS)
			glyphBatch.ChunksQueued = 0;
#endif
		}
#if defined(CANVAS_RETAINED_DRAWS)
		_retainedFrame++;
		_stringMemosCount = 0;
#endif
		// The runs of rectangles too, each record keeps the commands of its batches
		for (QuadBatch& quadBatch : _quadBatches) {
			quadBatch.LastCount = quadBatch.Count;
			quadBatch.Count = 0;
			quadBatch.Open = false;
			quadBatch.Direct = true;
			quadBatch.StandIn = nullptr;
			quadBatch.Batch = RenderBatcher::DirectBatch();
			quadBatch.BatchCommandsUsed = 0;
		}
		_openQuadRuns = 0;

		return false;
	}

	void Canvas::DrawRenderCommand(RenderCommand* command)
	{
		EndQuadRun(command->GetLayer());
		_currentRenderQueue->AddCommand(command);
	}

	void Canvas::DrawTexture(const Texture& texture, Vector2f pos, std::uint16_t z, Vector2f size, const Vector4f& texCoords, const Colorf& color, BlendMode blending, float angle, std::int32_t paletteOffset,
		Shader* shader)
	{
		// Apply the optional per-layer draw transform (menu section transitions; identity by default)
		pos = pos * LayerScale + LayerOffset;
		size = size * LayerScale;
		const Colorf finalColor = color * LayerColor;

#if defined(CANVAS_RETAINED_DRAWS)
		// The command this one would rent was set up with exactly this in the previous frame, it's queued as it is
		// (see CANVAS_RETAINED_DRAWS). The depth of its layer was committed for the clip planes of the camera.
		const std::int32_t slot = _renderCommandsCount;
		const Camera::ProjectionValues& projection = RenderResources::GetCurrentCamera()->GetProjectionValues();
		TextureMemo drawn;
		std::memset(static_cast<void*>(&drawn), 0, sizeof(drawn));
		drawn.Source = &texture;
		drawn.Palette = (paletteOffset >= 0 ? ContentResolver::Get().GetPaletteTexture() : nullptr);
		drawn.CustomShader = shader;
		const float drawnValues[] = {
			pos.X, pos.Y, size.X, size.Y, texCoords.X, texCoords.Y, texCoords.Z, texCoords.W,
			finalColor.R, finalColor.G, finalColor.B, finalColor.A, angle, LayerScale, LayerOffset.X, LayerOffset.Y,
			ClipRect.X, ClipRect.Y, ClipRect.W, ClipRect.H, projection.NearClip, projection.FarClip
		};
		static_assert(sizeof(drawnValues) <= sizeof(drawn.Values), "TextureMemo::Values is too small");
		std::memcpy(drawn.Values, drawnValues, sizeof(drawnValues));
		drawn.PaletteOffset = paletteOffset;
		drawn.Layer = z;
		drawn.Blending = std::uint8_t(blending);
		if (slot < std::int32_t(_textureMemos.size())) {
			TextureMemo& memo = _textureMemos[slot];
			if (memo.Frame != 0 && memo.Frame + 1 == _retainedFrame && std::memcmp(&memo, &drawn, offsetof(TextureMemo, Frame)) == 0) {
				EndQuadRun(z);
				RenderCommand* command = _renderCommands[slot].get();
				_renderCommandsCount++;
				command->SetVisitOrder(TakeVisitOrder());
				memo.Frame = _retainedFrame;
				_currentRenderQueue->AddCommand(command);
				return;
			}
		}
#endif

		Vector4f clippedTexCoords = texCoords;
		if (std::abs(angle) > 0.01f) {
			// A rotated rectangle can't be cut down, it's only left out if all of it is outside. It turns about its
			// center, so whatever the angle, all of it stays within the square around the circle through its corners.
			if (ClipRect.W > 0.0f && ClipRect.H > 0.0f) {
				const float radius = 0.5f * std::sqrt(size.X * size.X + size.Y * size.Y);
				Vector2f boundsPos = pos + size * 0.5f - Vector2f(radius, radius);
				Vector2f boundsSize = Vector2f(radius * 2.0f, radius * 2.0f);
				if (!ClipQuad(boundsPos, boundsSize, nullptr)) {
					return;
				}
			}
		} else if (!ClipQuad(pos, size, &clippedTexCoords)) {
			return;
		}

#if !defined(CANVAS_RETAINED_DRAWS)
		if (BatchedDraws && blending == BlendMode::Normal && shader == nullptr && AppendQuad(&texture,
			paletteOffset >= 0 ? QuadKind::Indexed : QuadKind::Textured, pos, z, size, clippedTexCoords, finalColor, angle, paletteOffset)) {
			return;
		}
#endif
		DrawTransformedTexture(texture, pos, z, size, clippedTexCoords, finalColor, blending, angle, paletteOffset, shader);

#if defined(CANVAS_RETAINED_DRAWS)
		if (_renderCommandsCount == slot + 1) {
			if (slot >= std::int32_t(_textureMemos.size())) {
				_textureMemos.resize(slot + 1);
			}
			drawn.Frame = _retainedFrame;
			std::memcpy(static_cast<void*>(&_textureMemos[slot]), &drawn, sizeof(drawn));
		}
#endif
	}

	void Canvas::DrawTextureBatched(const Texture& texture, Vector2f pos, std::uint16_t z, Vector2f size, const Vector4f& texCoords, const Colorf& color)
	{
		// Apply the optional per-layer draw transform (menu section transitions; identity by default)
		pos = pos * LayerScale + LayerOffset;
		size = size * LayerScale;
		const Colorf finalColor = color * LayerColor;

		Vector4f clippedTexCoords = texCoords;
		if (!ClipQuad(pos, size, &clippedTexCoords)) {
			return;
		}

		if (!AppendQuad(&texture, QuadKind::Textured, pos, z, size, clippedTexCoords, finalColor, 0.0f, -1)) {
			DrawTransformedTexture(texture, pos, z, size, clippedTexCoords, finalColor, BlendMode::Normal, 0.0f, -1);
		}
	}

	bool Canvas::AppendQuad(const Texture* texture, QuadKind kind, Vector2f pos, std::uint16_t z, Vector2f size, const Vector4f& texCoords,
		const Colorf& color, float angle, std::int32_t paletteOffset)
	{
		QuadBatch* record = GetQuadRun(texture, kind, z);
		if (record == nullptr) {
			return false;
		}
		RenderBatcher::DirectBatch& batch = record->Batch;
		if (batch.Count == batch.Capacity) {
			// Full, the run goes on in another batch, drawn right after this one
			RenderResources::GetRenderBatcher().EndDirectBatch(batch);
			record->RunCapacity = std::min<std::uint32_t>(record->RunCapacity * 2, 1024);
			record->StandIn->SetVisitOrder(TakeVisitOrder());
			if (!BeginQuadBatch(*record)) {
				return false;
			}
		}

		// Exactly what the command of its own would carry once committed, as a glyph in Font::DrawString()
		std::uint8_t* instance = batch.Instances + batch.Count * batch.Stride;
		float* modelMatrix = static_cast<float*>(static_cast<void*>(instance + record->ModelMatrixOffset));
		if (std::abs(angle) > 0.01f) {
			// Turned about its center, as a command of its own is
			Matrix4x4f worldMatrix = Matrix4x4f::Translation(pos.X, pos.Y, 0.0f);
			worldMatrix.Translate(size.X * 0.5f, size.Y * 0.5f, 0.0f);
			worldMatrix.RotateZ(angle);
			worldMatrix.Translate(size.X * -0.5f, size.Y * -0.5f, 0.0f);
			worldMatrix[3][2] = record->Depth;
			std::memcpy(modelMatrix, worldMatrix.Data(), 16 * sizeof(float));
		} else {
			modelMatrix[0] = 1.0f; modelMatrix[1] = 0.0f; modelMatrix[2] = 0.0f; modelMatrix[3] = 0.0f;
			modelMatrix[4] = 0.0f; modelMatrix[5] = 1.0f; modelMatrix[6] = 0.0f; modelMatrix[7] = 0.0f;
			modelMatrix[8] = 0.0f; modelMatrix[9] = 0.0f; modelMatrix[10] = 1.0f; modelMatrix[11] = 0.0f;
			modelMatrix[12] = pos.X; modelMatrix[13] = pos.Y; modelMatrix[14] = record->Depth; modelMatrix[15] = 1.0f;
		}
		float* instanceColor = static_cast<float*>(static_cast<void*>(instance + record->ColorOffset));
		instanceColor[0] = color.R; instanceColor[1] = color.G; instanceColor[2] = color.B; instanceColor[3] = color.A;
		if (kind != QuadKind::Solid) {
			float* texRect = static_cast<float*>(static_cast<void*>(instance + record->TexRectOffset));
			texRect[0] = texCoords.X; texRect[1] = texCoords.Y; texRect[2] = texCoords.Z; texRect[3] = texCoords.W;
		}
		float* spriteSize = static_cast<float*>(static_cast<void*>(instance + record->SpriteSizeOffset));
		spriteSize[0] = size.X;
		spriteSize[1] = size.Y;
		if (record->PaletteOffsetOffset >= 0) {
			*static_cast<float*>(static_cast<void*>(instance + record->PaletteOffsetOffset)) = (kind == QuadKind::Indexed ? float(paletteOffset) : 0.0f);
		}
		batch.Count++;
		record->Count++;
		// The batch is finished for what it holds after every rectangle, so it's drawn whole whenever the frame ends
		RenderResources::GetRenderBatcher().EndDirectBatch(batch);
		return true;
	}

	Canvas::QuadBatch* Canvas::GetQuadRun(const Texture* texture, QuadKind kind, std::uint16_t layer)
	{
		std::int32_t index = -1;
		if (_lastQuadBatch >= 0 && _lastQuadBatch < std::int32_t(_quadBatches.size()) && _quadBatches[_lastQuadBatch].Layer == layer &&
			_quadBatches[_lastQuadBatch].Kind == kind) {
			index = _lastQuadBatch;
		} else {
			for (std::int32_t i = 0; i < std::int32_t(_quadBatches.size()); i++) {
				if (_quadBatches[i].Layer == layer && _quadBatches[i].Kind == kind) {
					index = i;
					break;
				}
			}
			if (index < 0) {
				index = std::int32_t(_quadBatches.size());
				_quadBatches.emplace_back();
				_quadBatches[index].Layer = layer;
				_quadBatches[index].Kind = kind;
			}
		}
		_lastQuadBatch = index;

		QuadBatch& record = _quadBatches[index];
		if (!record.Direct) {
			return nullptr;
		}
		if (record.Open && record.QuadTexture == texture) {
			return &record;
		}
		// Another texture or shader, the rectangles of the run before are drawn under it
		EndQuadRun(layer);

		bool textureChanged = (record.QuadTexture != texture);
		if (record.StandIn == nullptr) {
			// The first run of the record in this frame: the stand-in, and everything its rectangles share
			textureChanged = false;
			record.StandIn = RentPooledCommand();
			Material& material = record.StandIn->GetMaterial();
			Shader* paletteShader = nullptr;
			Texture* palette = nullptr;
			if (kind == QuadKind::Indexed) {
				paletteShader = ContentResolver::Get().GetShader(PrecompiledShader::PaletteRemap);
				palette = ContentResolver::Get().GetPaletteTexture();
				if (paletteShader == nullptr || palette == nullptr) {
					record.Direct = false;
					return nullptr;
				}
			}
			const bool shaderChanged = (kind == QuadKind::Indexed
				? material.SetShader(paletteShader)
				: material.SetShaderProgramType(kind == QuadKind::Solid ? Material::ShaderProgramType::SpriteNoTexture : Material::ShaderProgramType::Sprite));
			if (shaderChanged) {
				material.ReserveUniformsDataMemory();
				record.StandIn->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
				auto* textureUniform = material.Uniform(Material::TextureUniformName);
				if (textureUniform && textureUniform->GetIntValue(0) != 0) {
					textureUniform->SetIntValue(0); // GL_TEXTURE0
				}
				auto* paletteUniform = material.Uniform("uTexturePalette");
				if (paletteUniform != nullptr) {
					paletteUniform->SetIntValue(1); // GL_TEXTURE1
				}
			}
			material.SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha, BlendingFactor::One, BlendingFactor::OneMinusSrcAlpha);
			SetTextureUnits(material, texture, palette);
			record.StandIn->SetLayer(layer);

			// Rectangles are written straight into the instances, member by member, at the offsets the stand-in's own
			// instance block has them, as glyphs are (see GetGlyphBatch())
			const RenderCommand::InstanceUniforms* instanceUniforms = record.StandIn->GetInstanceUniforms();
			RHI::UniformBlockCache* instanceBlock = record.StandIn->GetInstanceBlock();
			RHI::UniformCache* modelMatrix = (instanceBlock != nullptr ? instanceBlock->GetUniform(Material::ModelMatrixUniformName) : nullptr);
			if (instanceUniforms == nullptr || modelMatrix == nullptr || instanceUniforms->Color == nullptr || instanceUniforms->SpriteSize == nullptr ||
				(kind != QuadKind::Solid && instanceUniforms->TexRect == nullptr) || (kind == QuadKind::Indexed && instanceUniforms->PaletteOffset == nullptr)) {
				record.Direct = false;
				return nullptr;
			}
			const std::uint8_t* base = instanceBlock->GetDataPointer();
			record.ModelMatrixOffset = std::uint32_t(modelMatrix->GetDataPointer() - base);
			record.ColorOffset = std::uint32_t(instanceUniforms->Color->GetDataPointer() - base);
			record.TexRectOffset = (instanceUniforms->TexRect != nullptr ? std::uint32_t(instanceUniforms->TexRect->GetDataPointer() - base) : 0);
			record.SpriteSizeOffset = std::uint32_t(instanceUniforms->SpriteSize->GetDataPointer() - base);
			record.PaletteOffsetOffset = (instanceUniforms->PaletteOffset != nullptr
				? std::int32_t(instanceUniforms->PaletteOffset->GetDataPointer() - base) : -1);
			const Camera::ProjectionValues& projection = RenderResources::GetCurrentCamera()->GetProjectionValues();
			record.Depth = RenderCommand::CalculateDepth(layer, projection.NearClip, projection.FarClip);
		} else {
			// A run after something else drawn on the layer is drawn after that
			record.StandIn->SetVisitOrder(TakeVisitOrder());
		}
		if (textureChanged) {
			if (texture != nullptr) {
				record.StandIn->GetMaterial().SetTexture(0, *texture);
			} else {
				record.StandIn->GetMaterial().SetTexture(0, nullptr);
			}
		}
		record.QuadTexture = texture;

		// Most runs are a few shapes, the room grows when it's filled - the first one of the frame takes what the record took
		// in the previous frame, a weather of hundreds of particles fits it at once
		record.RunCapacity = (record.Count == 0 ? std::clamp<std::uint32_t>(record.LastCount, 16, 1024) : 16);
		if (!BeginQuadBatch(record)) {
			return nullptr;
		}
		record.Open = true;
		_openQuadRuns++;
		return &record;
	}

	bool Canvas::BeginQuadBatch(QuadBatch& record)
	{
		if (record.BatchCommandsUsed >= record.BatchCommands.size()) {
			record.BatchCommands.emplace_back(std::make_unique<RenderCommand>(RenderCommand::Type::Sprite));
		}
		RenderCommand* batchCommand = record.BatchCommands[record.BatchCommandsUsed].get();
		if (!RenderResources::GetRenderBatcher().BeginDirectBatch(*record.StandIn, record.RunCapacity, record.Batch, batchCommand)) {
			// The shader can't be batched this way, each rectangle gets a command of its own for the rest of the frame
			if (record.Open) {
				record.Open = false;
				_openQuadRuns--;
			}
			record.Direct = false;
			return false;
		}
		record.BatchCommandsUsed++;
		_currentRenderQueue->AddCommand(record.Batch.Command);
		return true;
	}

	void Canvas::EndQuadRunOnLayer(std::uint16_t layer)
	{
		for (QuadBatch& record : _quadBatches) {
			if (record.Open && record.Layer == layer) {
				record.Open = false;
				_openQuadRuns--;
				break;
			}
		}
	}

	std::uint16_t Canvas::TakeVisitOrder()
	{
		// The render queue orders commands of the same layer by their visit order before anything else, so a number
		// that grows with every command keeps them in the order they were drawn in (see OrderedDraws)
		if (!OrderedDraws) {
			return 0;
		}
		std::uint16_t visitOrder = _nextVisitOrder;
		if (_nextVisitOrder < UINT16_MAX) {
			_nextVisitOrder++;
		}
		return visitOrder;
	}

	void Canvas::DrawTransformedTexture(const Texture& texture, Vector2f pos, std::uint16_t z, Vector2f size, const Vector4f& clippedTexCoords,
		const Colorf& finalColor, BlendMode blending, float angle, std::int32_t paletteOffset, Shader* shader)
	{
		EndQuadRun(z);

		// An indexed texture (palette index in the red channel) is recolored at draw time through the shared palette
		// texture; paletteOffset selects the palette region (0 = default sprite palette). -1 = a plain RGBA texture.
		bool indexed = (paletteOffset >= 0);
		auto command = RentPooledCommand();
		bool shaderChanged = (shader != nullptr
			? command->GetMaterial().SetShader(shader)
			: indexed
				? command->GetMaterial().SetShader(ContentResolver::Get().GetShader(PrecompiledShader::PaletteRemap))
				: command->GetMaterial().SetShaderProgramType(Material::ShaderProgramType::Sprite));
		if (shaderChanged) {
			command->GetMaterial().ReserveUniformsDataMemory();
			command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);

			auto* textureUniform = command->GetMaterial().Uniform(Material::TextureUniformName);
			if (textureUniform && textureUniform->GetIntValue(0) != 0) {
				textureUniform->SetIntValue(0); // GL_TEXTURE0
			}
			auto* paletteUniform = command->GetMaterial().Uniform("uTexturePalette");
			if (paletteUniform != nullptr) {
				paletteUniform->SetIntValue(1); // GL_TEXTURE1
			}
		}

		// Use a separate alpha blend so the alpha channel of an RGBA render target accumulates correct "over" coverage,
		// otherwise drawing semi-transparent content over an opaque background would erode its alpha and let the
		// scene behind show through. Harmless for opaque/RGB targets (alpha ignored).
		switch (blending) {
			case BlendMode::Additive:
				command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::One, BlendingFactor::Zero, BlendingFactor::One);
				break;
			case BlendMode::Difference:
				command->GetMaterial().SetBlendingFactors(BlendingFactor::OneMinusDstColor, BlendingFactor::OneMinusSrcColor, BlendingFactor::Zero, BlendingFactor::One);
				break;
			default:
				command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha, BlendingFactor::One, BlendingFactor::OneMinusSrcAlpha);
				break;
		}

		// Resolved once per shader change instead of looked up in the block by name on every draw
		auto* instanceUniforms = command->GetInstanceUniforms();
		instanceUniforms->TexRect->SetFloatVector(clippedTexCoords.Data());
		instanceUniforms->SpriteSize->SetFloatVector(size.Data());
		instanceUniforms->Color->SetFloatVector(finalColor.Data());
		if (indexed && instanceUniforms->PaletteOffset != nullptr) {
			instanceUniforms->PaletteOffset->SetFloatValue((float)paletteOffset);
		}

		Matrix4x4f worldMatrix = Matrix4x4f::Translation(pos.X, pos.Y, 0.0f);
		if (std::abs(angle) > 0.01f) {
			worldMatrix.Translate(size.X * 0.5f, size.Y * 0.5f, 0.0f);
			worldMatrix.RotateZ(angle);
			worldMatrix.Translate(size.X * -0.5f, size.Y * -0.5f, 0.0f);
		}
		command->SetTransformation(worldMatrix);
		command->SetLayer(z);
		SetTextureUnits(command->GetMaterial(), &texture, indexed ? ContentResolver::Get().GetPaletteTexture() : nullptr);

		_currentRenderQueue->AddCommand(command);
	}

	void Canvas::DrawTextureWithPalette(const Texture& texture, const Texture& palette, Vector2f pos, std::uint16_t z, Vector2f size, const Vector4f& texCoords, const Colorf& color, float paletteOffset)
	{
		auto* shader = ContentResolver::Get().GetShader(PrecompiledShader::PaletteRemap);
		if (shader == nullptr) {
			// No palette shader - fall back to a plain textured draw (which applies the layer transform itself)
			DrawTexture(texture, pos, z, size, texCoords, color);
			return;
		}

		// Apply the optional per-layer draw transform (menu section transitions; identity by default)
		pos = pos * LayerScale + LayerOffset;
		size = size * LayerScale;
		const Colorf finalColor = color * LayerColor;

		Vector4f clippedTexCoords = texCoords;
		if (!ClipQuad(pos, size, &clippedTexCoords)) {
			return;
		}

		EndQuadRun(z);
		auto command = RentPooledCommand();
		if (command->GetMaterial().SetShader(shader)) {
			command->GetMaterial().ReserveUniformsDataMemory();
			command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);

			auto* textureUniform = command->GetMaterial().Uniform(Material::TextureUniformName);
			if (textureUniform && textureUniform->GetIntValue(0) != 0) {
				textureUniform->SetIntValue(0); // GL_TEXTURE0
			}
			auto* paletteUniform = command->GetMaterial().Uniform("uTexturePalette");
			if (paletteUniform != nullptr) {
				paletteUniform->SetIntValue(1); // GL_TEXTURE1
			}
		}

		command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha, BlendingFactor::One, BlendingFactor::OneMinusSrcAlpha);

		// Resolved once per shader change instead of looked up in the block by name on every draw
		auto* instanceUniforms = command->GetInstanceUniforms();
		instanceUniforms->TexRect->SetFloatVector(clippedTexCoords.Data());
		instanceUniforms->SpriteSize->SetFloatVector(size.Data());
		instanceUniforms->Color->SetFloatVector(finalColor.Data());
		if (instanceUniforms->PaletteOffset != nullptr) {
			instanceUniforms->PaletteOffset->SetFloatValue(paletteOffset);
		}

		command->SetTransformation(Matrix4x4f::Translation(pos.X, pos.Y, 0.0f));
		command->SetLayer(z);
		SetTextureUnits(command->GetMaterial(), &texture, &palette);

		_currentRenderQueue->AddCommand(command);
	}

	void Canvas::DrawSolid(Vector2f pos, std::uint16_t z, Vector2f size, const Colorf& color, BlendMode blending, float angle)
	{
		// Apply the optional per-layer draw transform (menu section transitions; identity by default)
		pos = pos * LayerScale + LayerOffset;
		size = size * LayerScale;
		Colorf finalColor = color * LayerColor;
		// The alpha fades the color towards the one that leaves what's behind as it is
		if (blending == BlendMode::Multiply) {
			float a = finalColor.A;
			finalColor = Colorf(1.0f - a + finalColor.R * a, 1.0f - a + finalColor.G * a, 1.0f - a + finalColor.B * a, 1.0f);
		} else if (blending == BlendMode::Screen || blending == BlendMode::Difference) {
			float a = finalColor.A;
			finalColor = Colorf(finalColor.R * a, finalColor.G * a, finalColor.B * a, 1.0f);
		}

		const bool rotated = (std::abs(angle) > 0.01f);
		if (rotated) {
			// Left out only if all of it is outside, as a rotated texture
			if (ClipRect.W > 0.0f && ClipRect.H > 0.0f) {
				const float radius = 0.5f * std::sqrt(size.X * size.X + size.Y * size.Y);
				Vector2f boundsPos = pos + size * 0.5f - Vector2f(radius, radius);
				Vector2f boundsSize = Vector2f(radius * 2.0f, radius * 2.0f);
				if (!ClipQuad(boundsPos, boundsSize, nullptr)) {
					return;
				}
			}
		} else if (!ClipQuad(pos, size, nullptr)) {
			return;
		}

#if !defined(CANVAS_RETAINED_DRAWS)
		if (BatchedDraws && blending == BlendMode::Normal && AppendQuad(nullptr, QuadKind::Solid, pos, z, size, Vector4f::Zero, finalColor, angle, -1)) {
			return;
		}
#endif
		EndQuadRun(z);
		auto command = RentPooledCommand();
		if (command->GetMaterial().SetShaderProgramType(Material::ShaderProgramType::SpriteNoTexture)) {
			command->GetMaterial().ReserveUniformsDataMemory();
			command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
			// Required to reset render command properly
			//command->SetTransformation(command->transformation());
		}

		switch (blending) {
			case BlendMode::Additive:
				command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::One, BlendingFactor::Zero, BlendingFactor::One);
				break;
			case BlendMode::Multiply:
				command->GetMaterial().SetBlendingFactors(BlendingFactor::DstColor, BlendingFactor::Zero, BlendingFactor::Zero, BlendingFactor::One);
				break;
			case BlendMode::Screen:
				command->GetMaterial().SetBlendingFactors(BlendingFactor::OneMinusDstColor, BlendingFactor::One, BlendingFactor::Zero, BlendingFactor::One);
				break;
			case BlendMode::Difference:
				command->GetMaterial().SetBlendingFactors(BlendingFactor::OneMinusDstColor, BlendingFactor::OneMinusSrcColor, BlendingFactor::Zero, BlendingFactor::One);
				break;
			default:
				command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha, BlendingFactor::One, BlendingFactor::OneMinusSrcAlpha);
				break;
		}

		// Resolved once per shader change instead of looked up in the block by name on every draw
		auto* instanceUniforms = command->GetInstanceUniforms();
		instanceUniforms->SpriteSize->SetFloatVector(size.Data());
		instanceUniforms->Color->SetFloatVector(finalColor.Data());

		Matrix4x4f worldMatrix = Matrix4x4f::Translation(pos.X, pos.Y, 0.0f);
		if (rotated) {
			worldMatrix.Translate(size.X * 0.5f, size.Y * 0.5f, 0.0f);
			worldMatrix.RotateZ(angle);
			worldMatrix.Translate(size.X * -0.5f, size.Y * -0.5f, 0.0f);
		}
		command->SetTransformation(worldMatrix);
		command->SetLayer(z);
		SetTextureUnits(command->GetMaterial(), nullptr, nullptr);

		_currentRenderQueue->AddCommand(command);
	}

	void Canvas::DrawSideBars(const Recti& box, std::uint16_t z)
	{
		if (box.X > 0) {
			DrawSolid(Vector2f::Zero, z, Vector2f((float)box.X, (float)ViewSize.Y), Colorf::Black);
			DrawSolid(Vector2f((float)(box.X + box.W), 0.0f), z, Vector2f((float)(ViewSize.X - box.X - box.W), (float)ViewSize.Y), Colorf::Black);
		}
	}

	RenderCommand* Canvas::RentGlyphCommand(const Texture& fontTexture, Shader* colorizeShader)
	{
		RenderCommand* command = RentPooledCommand();
		command->SetType(RenderCommand::Type::Text);
		const bool shaderChanged = (colorizeShader != nullptr
			? command->GetMaterial().SetShader(colorizeShader)
			: command->GetMaterial().SetShaderProgramType(Material::ShaderProgramType::Sprite));
		if (shaderChanged) {
			command->GetMaterial().ReserveUniformsDataMemory();
			command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);

			auto* textureUniform = command->GetMaterial().Uniform(Material::TextureUniformName);
			if (textureUniform && textureUniform->GetIntValue(0) != 0) {
				textureUniform->SetIntValue(0); // GL_TEXTURE0
			}
		}

		// Separate alpha blend so text (e.g. semi-transparent shadows) accumulates correct alpha coverage
		// when drawn into an RGBA render target, harmless for opaque/RGB targets
		if (AdditiveText) {
			command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::One, BlendingFactor::Zero, BlendingFactor::One);
		} else {
			command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha, BlendingFactor::One, BlendingFactor::OneMinusSrcAlpha);
		}
		SetTextureUnits(command->GetMaterial(), &fontTexture, nullptr);
		return command;
	}

	std::int32_t Canvas::GetGlyphBatch(const Texture& fontTexture, Shader* colorizeShader, std::uint16_t layer)
	{
		// A text drawn over rectangles of its layer comes after them
		EndQuadRun(layer);

		const bool colorized = (colorizeShader != nullptr);
		std::int32_t index = -1, unusedIndex = -1;
		for (std::int32_t i = 0; i < std::int32_t(_glyphBatches.size()); i++) {
			const GlyphBatch& glyphBatch = _glyphBatches[i];
			if (glyphBatch.FontTexture == &fontTexture && glyphBatch.Colorized == colorized && glyphBatch.Additive == AdditiveText && glyphBatch.Layer == layer) {
				index = i;
				break;
			}
			// A record used neither in this frame nor in the previous one can take the new key
			if (unusedIndex < 0 && !glyphBatch.Active && glyphBatch.LastCount == 0) {
				unusedIndex = i;
			}
		}
		if (index < 0) {
			if (unusedIndex >= 0) {
				index = unusedIndex;
			} else {
				index = std::int32_t(_glyphBatches.size());
				_glyphBatches.emplace_back();
			}
			GlyphBatch& glyphBatch = _glyphBatches[index];
			glyphBatch = GlyphBatch();
			glyphBatch.FontTexture = &fontTexture;
			glyphBatch.Colorized = colorized;
			glyphBatch.Additive = AdditiveText;
			glyphBatch.Layer = layer;
		}

		GlyphBatch& glyphBatch = _glyphBatches[index];
		if (!glyphBatch.Active) {
#if defined(CANVAS_RETAINED_DRAWS)
			// A record that was set up before goes on with the chunks it has, a new one is given a stand-in
			// only when it's needed (see NextRetainedChunk())
			const Camera::ProjectionValues& clipPlanes = RenderResources::GetCurrentCamera()->GetProjectionValues();
			if (glyphBatch.Retained && glyphBatch.ColorizeShader == colorizeShader &&
				glyphBatch.NearClip == clipPlanes.NearClip && glyphBatch.FarClip == clipPlanes.FarClip) {
				glyphBatch.Active = true;
				glyphBatch.Direct = true;
				glyphBatch.VisitOrder = TakeVisitOrder();
				return index;
			}
			glyphBatch.Retained = false;
			glyphBatch.Chunks.clear();
			glyphBatch.Serial = ++_lastGlyphBatchSerial;
#endif
			// The first glyph of the record in this frame: the stand-in, and everything its glyphs share
			glyphBatch.Active = true;
			glyphBatch.Direct = false;
			glyphBatch.StandIn = RentGlyphCommand(fontTexture, colorizeShader);
			glyphBatch.StandIn->SetLayer(layer);

			// Glyphs are written straight into the instances, member by member, at the offsets the stand-in's own
			// instance block has them - the batched shader's instances are laid out exactly like that block
			const RenderCommand::InstanceUniforms* instanceUniforms = glyphBatch.StandIn->GetInstanceUniforms();
			RHI::UniformBlockCache* instanceBlock = glyphBatch.StandIn->GetInstanceBlock();
			RHI::UniformCache* modelMatrix = (instanceBlock != nullptr ? instanceBlock->GetUniform(Material::ModelMatrixUniformName) : nullptr);
			if (instanceUniforms != nullptr && modelMatrix != nullptr && instanceUniforms->Color != nullptr &&
				instanceUniforms->TexRect != nullptr && instanceUniforms->SpriteSize != nullptr) {
				const std::uint8_t* base = instanceBlock->GetDataPointer();
				glyphBatch.ModelMatrixOffset = std::uint32_t(modelMatrix->GetDataPointer() - base);
				glyphBatch.ColorOffset = std::uint32_t(instanceUniforms->Color->GetDataPointer() - base);
				glyphBatch.TexRectOffset = std::uint32_t(instanceUniforms->TexRect->GetDataPointer() - base);
				glyphBatch.SpriteSizeOffset = std::uint32_t(instanceUniforms->SpriteSize->GetDataPointer() - base);
				glyphBatch.PaletteOffsetOffset = (instanceUniforms->PaletteOffset != nullptr
					? std::int32_t(instanceUniforms->PaletteOffset->GetDataPointer() - base) : -1);
				// What RenderCommand::CommitNodeTransformation() puts in the z translation of a command on this layer
				const Camera::ProjectionValues& projection = RenderResources::GetCurrentCamera()->GetProjectionValues();
				glyphBatch.Depth = RenderCommand::CalculateDepth(layer, projection.NearClip, projection.FarClip);
				glyphBatch.Direct = true;
#if defined(CANVAS_RETAINED_DRAWS)
				glyphBatch.Retained = true;
				glyphBatch.ColorizeShader = colorizeShader;
				glyphBatch.NearClip = projection.NearClip;
				glyphBatch.FarClip = projection.FarClip;
				glyphBatch.VisitOrder = glyphBatch.StandIn->GetVisitOrder();
#endif
			}
		}
		return index;
	}

	RenderCommand* Canvas::NextGlyphBatchCommand(GlyphBatch& glyphBatch)
	{
		if (glyphBatch.BatchCommandsUsed >= glyphBatch.BatchCommands.size()) {
			glyphBatch.BatchCommands.emplace_back(std::make_unique<RenderCommand>(RenderCommand::Type::Text));
		}
		return glyphBatch.BatchCommands[glyphBatch.BatchCommandsUsed++].get();
	}

#if defined(CANVAS_RETAINED_DRAWS)
	bool Canvas::NextRetainedChunk(GlyphBatch& glyphBatch)
	{
		const std::uint32_t index = glyphBatch.ChunksQueued;
		if (index >= glyphBatch.Chunks.size()) {
			if (glyphBatch.StandIn == nullptr) {
				glyphBatch.StandIn = RentGlyphCommand(*glyphBatch.FontTexture, glyphBatch.ColorizeShader);
				glyphBatch.StandIn->SetLayer(glyphBatch.Layer);
			}
			// A HUD counter is a few glyphs, a menu a few hundred
			GlyphBatch::RetainedChunk& chunk = glyphBatch.Chunks.emplace_back();
			chunk.Command = std::make_unique<RenderCommand>(RenderCommand::Type::Text);
			RenderBatcher::DirectBatch batch;
			if (!RenderResources::GetRenderBatcher().BeginDirectBatch(*glyphBatch.StandIn, 16u << std::min<std::uint32_t>(index, 2), batch, chunk.Command.get(), &chunk.Memory)) {
				glyphBatch.Chunks.pop_back();
				glyphBatch.Batch = RenderBatcher::DirectBatch();
				return false;
			}
			chunk.InstancesBlock = batch.InstancesBlock;
			chunk.Instances = batch.Instances;
			chunk.Capacity = batch.Capacity;
			glyphBatch.Stride = batch.Stride;
		}

		GlyphBatch::RetainedChunk& chunk = glyphBatch.Chunks[index];
		glyphBatch.ChunksQueued++;
		chunk.Command->SetVisitOrder(glyphBatch.VisitOrder);
		glyphBatch.Batch.Command = chunk.Command.get();
		glyphBatch.Batch.InstancesBlock = chunk.InstancesBlock;
		glyphBatch.Batch.Instances = chunk.Instances;
		glyphBatch.Batch.Stride = glyphBatch.Stride;
		glyphBatch.Batch.Capacity = chunk.Capacity;
		glyphBatch.Batch.Count = 0;
		_currentRenderQueue->AddCommand(chunk.Command.get());
		return true;
	}

	bool Canvas::RepeatString(const StringMemo::Arguments& arguments, std::int32_t& charOffset, StringMemo*& memo)
	{
		if (_stringMemosCount >= _stringMemos.size()) {
			_stringMemos.emplace_back();
		}
		memo = &_stringMemos[_stringMemosCount++];

		if (memo->Frame != 0 && memo->Frame + 1 == _retainedFrame && std::memcmp(&memo->Drawn, &arguments, sizeof(arguments)) == 0) {
			// The glyphs are still in place only if each record is the same one and has taken as many glyphs so
			// far as it had then, a record is filled from its start in every frame
			bool repeatable = true;
			for (const StringMemo::Part& part : memo->Parts) {
				if (part.Count == 0) {
					continue;
				}
				if (part.Record >= std::int32_t(_glyphBatches.size()) || _glyphBatches[part.Record].Serial != part.Serial) {
					repeatable = false;
					break;
				}
				const GlyphBatch& before = _glyphBatches[part.Record];
				const std::int32_t index = GetGlyphBatch(*before.FontTexture, before.ColorizeShader, before.Layer);
				const GlyphBatch& record = _glyphBatches[part.Record];
				std::uint32_t capacity = 0;
				for (const GlyphBatch::RetainedChunk& chunk : record.Chunks) {
					capacity += chunk.Capacity;
				}
				if (index != part.Record || record.Serial != part.Serial || !record.Direct || record.Count != part.First || capacity < part.First + part.Count) {
					repeatable = false;
					break;
				}
			}

			if (repeatable) {
				RenderBatcher& batcher = RenderResources::GetRenderBatcher();
				for (const StringMemo::Part& part : memo->Parts) {
					if (part.Count == 0) {
						continue;
					}
					GlyphBatch& record = _glyphBatches[part.Record];
					RenderBatcher::DirectBatch& batch = record.Batch;
					std::uint32_t left = part.Count;
					while (left > 0) {
						if (batch.Count == batch.Capacity) {
							batcher.EndDirectBatch(batch);
							NextRetainedChunk(record);
						}
						const std::uint32_t taken = std::min(left, batch.Capacity - batch.Count);
						batch.Count += taken;
						left -= taken;
					}
					record.Count += part.Count;
					batcher.EndDirectBatch(batch);
				}
				memo->Frame = _retainedFrame;
				charOffset = memo->CharOffsetAfter;
				return true;
			}
		}

		std::memcpy(static_cast<void*>(&memo->Drawn), &arguments, sizeof(arguments));
		for (StringMemo::Part& part : memo->Parts) {
			part = StringMemo::Part();
		}
		memo->Frame = 0;
		return false;
	}
#endif

	void Canvas::FinishGlyphBatches()
	{
		RenderBatcher& batcher = RenderResources::GetRenderBatcher();
		for (GlyphBatch& glyphBatch : _glyphBatches) {
			if (glyphBatch.Active) {
				batcher.EndDirectBatch(glyphBatch.Batch);
			}
		}
	}

	Vector2f Canvas::ApplyAlignment(Alignment align, Vector2f vec, Vector2f size)
	{
		Vector2f result = vec;

		// Sprites are aligned to center by default
		switch (align & Alignment::HorizontalMask) {
			case Alignment::Center: result.X -= size.X * 0.5f; break;
			case Alignment::Right: result.X -= size.X; break;
		}
		switch (align & Alignment::VerticalMask) {
			case Alignment::Center: result.Y -= size.Y * 0.5f; break;
			case Alignment::Bottom: result.Y -= size.Y; break;
		}

		return result;
	}

	RenderCommand* Canvas::RentRenderCommand()
	{
		RenderCommand* command = RentPooledCommand();
		// Textures of a previous frame may be freed since, an untextured draw (the transition) would bind them
		SetTextureUnits(command->GetMaterial(), nullptr, nullptr);
		return command;
	}

	RenderCommand* Canvas::RentPooledCommand()
	{
		RenderCommand* command;
		if (_renderCommandsCount < _renderCommands.size()) {
			command = _renderCommands[_renderCommandsCount].get();
			command->SetType(RenderCommand::Type::Sprite);
		} else {
			command = _renderCommands.emplace_back(std::make_unique<RenderCommand>(RenderCommand::Type::Sprite)).get();
			command->GetMaterial().SetBlendingEnabled(true);
		}
		_renderCommandsCount++;

		command->SetVisitOrder(TakeVisitOrder());
		return command;
	}

	bool Canvas::ClipQuadToRect(Vector2f& pos, Vector2f& size, Vector4f* texCoords) const
	{
		const float x0 = pos.X, y0 = pos.Y;
		const float x1 = pos.X + size.X, y1 = pos.Y + size.Y;
		const float cx0 = std::max(x0, ClipRect.X);
		const float cy0 = std::max(y0, ClipRect.Y);
		const float cx1 = std::min(x1, ClipRect.X + ClipRect.W);
		const float cy1 = std::min(y1, ClipRect.Y + ClipRect.H);
		if (cx1 <= cx0 || cy1 <= cy0) {
			return false;
		}
		if (cx0 == x0 && cy0 == y0 && cx1 == x1 && cy1 == y1) {
			// Entirely inside
			return true;
		}

		if (texCoords != nullptr && size.X > 0.0f && size.Y > 0.0f) {
			// A texture coordinate is `t * scale + offset` for `t` running from 0 to 1 across the rectangle, so the
			// part that is left runs from `left` to `right` of the original `t`
			const float left = (cx0 - x0) / size.X, right = (cx1 - x0) / size.X;
			const float top = (cy0 - y0) / size.Y, bottom = (cy1 - y0) / size.Y;
			const Vector4f original = *texCoords;
			texCoords->X = original.X * (right - left);
			texCoords->Y = original.Y + original.X * left;
			texCoords->Z = original.Z * (bottom - top);
			texCoords->W = original.W + original.Z * top;
		}

		pos = Vector2f(cx0, cy0);
		size = Vector2f(cx1 - cx0, cy1 - cy0);
		return true;
	}
}