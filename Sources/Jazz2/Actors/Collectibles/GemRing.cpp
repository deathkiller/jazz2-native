#include "GemRing.h"
#include "../../ContentResolver.h"
#include "../../ILevelHandler.h"
#include "../../Events/EventSpawner.h"
#include "../../Tiles/TileMap.h"
#include "../Player.h"

#include "../../../nCine/Graphics/RenderQueue.h"

namespace Jazz2::Actors::Collectibles
{
	GemRing::GemRing()
		: _speed(0.0f), _phase(0.0f), _collected(false), _isGem(true), _gemType(0), _count(0), _collectedPhase(0.0f)
	{
	}

	void GemRing::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Collectible/Gems"_s);
	}

	Task<bool> GemRing::OnActivatedAsync(const ActorActivationDetails& details)
	{
		async_await CollectibleBase::OnActivatedAsync(details);

		EventParamsReader params(details);
		_count = params.GetUint8(0);
		if (_count == 0) {
			_count = 8;
		}
		std::int32_t speed = params.GetUint8(1);
		_speed = (speed > 0 ? speed : 8) * SpeedUnit;
		_untouched = false;

		// Red gems if there's no content set
		EventType contentType = (EventType)params.GetUint16(2);
		_isGem = true;
		if (contentType == EventType::Gem) {
			_gemType = params.GetUint8(4) & 0x03;
		} else if (contentType != EventType::Empty && contentType != details.Type) {
			std::uint8_t contentParams[SpawnParamsSize] = {};
			std::memcpy(contentParams, &details.Params[4], SpawnParamsSize - 4);
			_content = _levelHandler->EventSpawner()->SpawnEvent(contentType, contentParams, GetState() & ActorState::GivesNoScore,
				Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer()));
			_isGem = (runtime_cast<CollectibleBase>(_content.get()) == nullptr);
		}

		SetState(ActorState::SkipPerPixelCollisions, true);

		async_await RequestMetadataAsync("Collectible/Gems"_s);

		auto& resolver = ContentResolver::Get();
		if (!resolver.IsHeadless()) {
			for (std::int32_t i = 0; i < _count; i++) {
				ChainPiece& piece = _pieces.emplace_back();
				piece.Scale = 0.8f;
				piece.Command = std::make_unique<RenderCommand>(RenderCommand::Type::Sprite);
				piece.Command->GetMaterial().SetShaderProgramType(Material::ShaderProgramType::Sprite);
				piece.Command->GetMaterial().SetBlendingEnabled(true);
				piece.Command->GetMaterial().ReserveUniformsDataMemory();
				piece.Command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);

				auto* textureUniform = piece.Command->GetMaterial().Uniform(Material::TextureUniformName);
				if (textureUniform && textureUniform->GetIntValue(0) != 0) {
					textureUniform->SetIntValue(0); // GL_TEXTURE0
				}
			}
		}

		async_return true;
	}

	void GemRing::OnUpdate(float timeMult)
	{
		if (_collected) {
			if (_collectedPhase > 100.0f) {
				DecreaseHealth(INT32_MAX);
				return;
			}

			for (int i = 0; i < _pieces.size(); i++) {
				float angle = _phase * (1.0f + _collectedPhase * 0.001f) + (i * fTwoPi / _pieces.size());
				float distance = 8 * 4 + _collectedPhase * 3.6f;
				float sinAngle, cosAngle;
				sincosApprox(angle, sinAngle, cosAngle);
				_pieces[i].Pos = Vector2f(_pos.X + cosAngle * distance, _pos.Y + sinAngle * distance);
				_pieces[i].Angle = angle + fPiOver2;
				_pieces[i].Scale += 0.02f * timeMult;
			}

			_phase += timeMult * _speed * 3.0f;
			_collectedPhase += timeMult;
		} else {
			for (int i = 0; i < _pieces.size(); i++) {
				float angle = _phase + (i * fTwoPi / _pieces.size());
				float distance = 8 * (4 + sinApprox(_phase * PulseSpeed / _speed));
				float sinAngle, cosAngle;
				sincosApprox(angle, sinAngle, cosAngle);
				_pieces[i].Pos = Vector2f(_pos.X + cosAngle * distance, _pos.Y + sinAngle * distance);
				_pieces[i].Angle = angle + fPiOver2;
			}

			_phase += timeMult * _speed;
		}
	}

	void GemRing::OnUpdateHitbox()
	{
		// Everything the player can collect it from, see OnCollect()
		AABBInner = AABBf(_pos.X - Reach, _pos.Y - Reach, _pos.X + Reach, _pos.Y + Reach);
	}

	void GemRing::OnPersistState(ActorStateArchive& ar)
	{
		CollectibleBase::OnPersistState(ar);

		ar.ValueAsLE(_phase);
		ar.Bool(_collected);
		ar.ValueAsLE(_collectedPhase);

		if (ar.IsLoading() && _collected) {
			// Pieces grow by the same rate as the collected phase advances
			for (auto& piece : _pieces) {
				piece.Scale = 0.8f + _collectedPhase * 0.02f;
			}
		}
	}

	bool GemRing::OnDraw(RenderQueue& renderQueue)
	{
		if (!_pieces.empty()) {
			const GraphicResource* res = (_isGem ? _metadata->FindAnimation((AnimState)_gemType) : static_cast<CollectibleBase*>(_content.get())->GetGraphics());
			if (res != nullptr && res->Base != nullptr && res->Base->TextureDiffuse != nullptr) {
				// All pieces of the other content show the same frame, 4 ticks of the original each
				std::int32_t sharedFrame = (std::int32_t)(_levelHandler->GetElapsedFrames() * (70.0f / 60.0f / 4.0f));
				Vector2i texSize = res->Base->TextureDiffuse->GetSize();
				auto& resolver = ContentResolver::Get();
				bool indexed = ((res->Base->Flags & GenericGraphicResourceFlags::Indexed) == GenericGraphicResourceFlags::Indexed);

				for (std::int32_t i = 0; i < _pieces.size(); i++) {
					auto command = _pieces[i].Command.get();
					resolver.ConfigureSpriteShader(*command, indexed);

					std::int32_t curAnimFrame = res->FrameOffset + ((_isGem ? i : sharedFrame) % res->FrameCount);
					Recti frameRect = res->Base->GetFrameRect(curAnimFrame);
					float texScaleX = (float(frameRect.W) / float(texSize.X));
					float texBiasX = (float(frameRect.X) / float(texSize.X));
					float texScaleY = (float(frameRect.H) / float(texSize.Y));
					float texBiasY = (float(frameRect.Y) / float(texSize.Y));

					auto instanceBlock = command->GetInstanceBlock();
					instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(texScaleX, texBiasX, texScaleY, texBiasY);
					instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(frameRect.W * _pieces[i].Scale, frameRect.H * _pieces[i].Scale);
					instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(Colorf(1.0f, 1.0f, 1.0f, _isGem ? 0.7f : 1.0f).Data());

					auto& pos = _pieces[i].Pos;
					command->SetTransformation(Matrix4x4f::Translation(pos.X, pos.Y, 0.0f).RotateZ(_pieces[i].Angle));
					command->SetLayer(_renderer.GetLayer() - 2);
					resolver.BindSpritePalette(*command, *res->Base->TextureDiffuse.get(), indexed, res->PaletteOffset);

					renderQueue.AddCommand(command);
				}
			}
		}

		return true;
	}

	void GemRing::OnCollect(Player* player)
	{
		if (_collected || (player->GetPos() - _pos).SqrLength() >= Reach * Reach) {
			return;
		}

		if (_isGem) {
			player->AddGems(_gemType, _count);
			GiveScore(player, _count * 100 * (_gemType == 1 ? 5 : (_gemType == 2 ? 10 : 1)));
		} else {
			// The ring stays if the player takes none of the pieces
			bool isTaken = false;
			for (std::int32_t i = 0; i < _count; i++) {
				isTaken |= static_cast<CollectibleBase*>(_content.get())->CollectDetached(player);
			}
			if (!isTaken) {
				return;
			}
		}

		_collected = true;
		SetState(ActorState::CollideWithOtherActors, false);
	}
}