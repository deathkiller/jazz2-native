#include "CharacterPreview.h"
#include "IMenuContainer.h"
#include "MenuResources.h"
#include "../Canvas.h"
#include "../../ContentResolver.h"

#include <algorithm>

using namespace Jazz2::UI::Menu::Resources;

namespace Jazz2::UI::Menu
{
	namespace
	{
		// The previews point straight at each character's idle sheet, declared among the (deferred) menu
		// elements, so they cost nothing until they are drawn. Requesting the full player metadata
		// instead would pull in every animation and sound that character has (70-ish each), which is far more
		// than the Dreamcast's 16 MB of main RAM can hold next to the menu itself - it ran out of both RAM and
		// video memory and aborted. These previews draw one idle frame.
		constexpr AnimState PreviewStates[] = { CharacterPreviewJazz, CharacterPreviewSpaz, CharacterPreviewLori };
		constexpr PlayerType PreviewTypes[] = { PlayerType::Jazz, PlayerType::Spaz, PlayerType::Lori };
	}

	CharacterPreview::CharacterPreview()
		: _metadata(nullptr), _paletteColor(0), _loaded(false)
	{
	}

	CharacterPreview::~CharacterPreview()
	{
	}

	void CharacterPreview::Draw(Canvas* canvas, std::uint32_t furColor, float left, float right, float maxCenterX, float centerY, float maxScale)
	{
		if (!_loaded) {
			_loaded = true;
			_metadata = ContentResolver::Get().RequestMetadata("UI/MainMenu"_s);
		}
		if (_metadata == nullptr) {
			return;
		}

		if (_palettes[0] == nullptr || _paletteColor != furColor) {
			_paletteColor = furColor;
			for (std::int32_t i = 0; i < CharacterCount; i++) {
				ContentResolver::Get().ApplyPlayerColorPalette(_palettes[i], furColor, PreviewTypes[i]);
			}
		}

		GraphicResource* available[CharacterCount];
		float widestFrame = 0.0f;
		std::int32_t count = 0;
		for (std::int32_t i = 0; i < CharacterCount; i++) {
			auto* res = _metadata->FindAnimation(PreviewStates[i]);
			if (_palettes[i] == nullptr || res == nullptr || res->Base == nullptr || res->Base->TextureDiffuse == nullptr) {
				available[i] = nullptr;
				continue;
			}
			available[i] = res;
			widestFrame = std::max(widestFrame, (float)res->Base->FrameDimensions.X);
			count++;
		}
		if (count == 0) {
			return;
		}

		constexpr float StepAtFullSize = 32.0f;
		constexpr float MinScale = 0.5f;
		float rowWidth = StepAtFullSize * (count - 1) + widestFrame;
		float scale = std::min(maxScale, (right - left) / rowWidth);
		if (scale < MinScale) {
			return;
		}

		float step = StepAtFullSize * scale;
		float x = std::min(maxCenterX, right - rowWidth * scale * 0.5f) - step * (count - 1) * 0.5f;

		for (std::int32_t i = 0; i < CharacterCount; i++) {
			auto* res = available[i];
			if (res == nullptr) {
				continue;
			}

			GenericGraphicResource* base = res->Base;
			std::int32_t frameCount = (res->FrameCount > 0 ? res->FrameCount : 1);
			float animDuration = (res->AnimDuration > 0.0f ? res->AnimDuration : 1.0f);
			std::int32_t frame = res->FrameOffset + ((std::int32_t)(canvas->AnimTime * frameCount / animDuration) % frameCount);
			Vector2i texSize = base->TextureDiffuse->GetSize();
			Recti frameRect = base->GetFrameRect(frame);
			Vector4f texCoords = Vector4f(
				(float)frameRect.W / texSize.X,
				(float)frameRect.X / texSize.X,
				(float)frameRect.H / texSize.Y,
				(float)frameRect.Y / texSize.Y);

			// Centred by the full cell, then shifted to this frame's area within it, so a trimmed
			// frame stays where the untrimmed one would have been
			Vector2f size = Vector2f(frameRect.W * scale, frameRect.H * scale);
			Vector2i frameOffset = base->GetFrameOffset(frame);
			Vector2f pos = Canvas::ApplyAlignment(Alignment::Center, Vector2f(x, centerY), base->FrameDimensions.As<float>() * scale);
			pos += Vector2f(frameOffset.X * scale, frameOffset.Y * scale);
			canvas->DrawTextureWithPalette(*base->TextureDiffuse, *_palettes[i], pos, IMenuContainer::MainLayer, size, texCoords, Colorf::White);

			x += step;
		}
	}
}