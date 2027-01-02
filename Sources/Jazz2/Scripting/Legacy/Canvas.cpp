#if defined(WITH_ANGELSCRIPT)

#include "Canvas.h"
#include "AnimationTables.h"
#include "ObjectHost.h"
#include "Player.h"
#include "WorldCanvas.h"
#include "Internal.h"

#include "../../Actors/Player.h"
#if defined(WITH_MULTIPLAYER)
#	include "../../Actors/Multiplayer/RemoteActor.h"
#endif
#include "../../Compatibility/JJ2Strings.h"
#include "../../Tiles/TileMap.h"
#include "../../UI/HUD.h"

#include "../../../nCine/Application.h"
#include "../../../nCine/Base/Algorithms.h"
#include "../../../nCine/Base/Random.h"
#include "../../../nCine/Graphics/Texture.h"
#include "../../../nCine/Graphics/RenderQueue.h"
#include "../../../nCine/Graphics/RenderResources.h"
#include "../../../nCine/Graphics/Viewport.h"

#include <algorithm>
#include <cmath>

#include <Containers/StringConcatenable.h>

using namespace Jazz2::Tiles;

namespace Jazz2::Scripting
{
	// How text of a size (STRING::Size) is drawn, as JJ2+ draws it - in the small font, in the medium one, or in one about twice
	// as large, the medium one scaled here; with its spacing, and moved by `OffsetY` so the glyphs are where they are against the
	// position the script gives there (it puts the small text on it, the larger ones mostly below it) - measured in JJ2+, and
	// then drawn smaller by `ScriptTextScale`
	struct ScriptTextStyle {
		UI::Font* Font;
		float Scale;
		float CharSpacing;
		float LineSpacing;
		float OffsetY;
	};

	// The medium and large text of scripts is drawn a quarter smaller than in JJ2+, it looks too big in this game - the small
	// font is the one of the game, so it stays as large as JJ2+ draws it
	constexpr float ScriptTextScale = 0.75f;

	static ScriptTextStyle GetScriptTextStyle(std::uint32_t size)
	{
		auto& resolver = ContentResolver::Get();
		UI::Font* mediumFont = resolver.GetFont(FontType::Medium);
		ScriptTextStyle style;
		switch (size) {
			case 1:	// SMALL
				style = { resolver.GetFont(FontType::Small), 1.0f, 1.12f, 1.0f, -13.0f };
				break;
			case 2:	// LARGE
				style = (mediumFont != nullptr
					? ScriptTextStyle { mediumFont, 1.9f, 1.0f, 1.23f, -13.0f }
					: ScriptTextStyle { resolver.GetFont(FontType::Small), 2.9f, 1.0f, 1.0f, -13.0f });
				break;
			default:
			case 0:	// MEDIUM
				style = (mediumFont != nullptr
					? ScriptTextStyle { mediumFont, 1.0f, 1.0f, 1.23f, -10.0f }
					: ScriptTextStyle { resolver.GetFont(FontType::Small), 1.6f, 1.0f, 1.0f, -10.0f });
				break;
		}
		if (size != 1) {
			style.Scale *= ScriptTextScale;
			style.OffsetY *= ScriptTextScale;
		}
		return style;
	}

	// JJ2+ adds `jjTEXTAPPEARANCE::spacing` pixels after every character (1 as the style draws it), the font of the game
	// only scales the advances, so the difference is spread over the characters of the recoded text by their average width
	static float GetAppearanceCharSpacing(const ScriptTextStyle& style, StringView recodedText, std::int32_t spacing)
	{
		if (spacing == 1 || style.Font == nullptr) {
			return style.CharSpacing;
		}
		SmallVector<char, 256> flat;
		std::int32_t glyphCount = 0;
		for (std::size_t i = 0; i < recodedText.size(); i++) {
			char c = recodedText[i];
			if (c == '\n') {
				continue;
			}
			flat.push_back(c);
			if (c == '\f') {
				// A formatting tag, up to its closing bracket, or a single character
				if (i + 1 < recodedText.size() && recodedText[i + 1] == '[') {
					while (++i < recodedText.size()) {
						flat.push_back(recodedText[i]);
						if (recodedText[i] == ']') {
							break;
						}
					}
				} else if (i + 1 < recodedText.size()) {
					flat.push_back(recodedText[++i]);
				}
			} else if ((std::uint8_t(c) & 0xC0) != 0x80) {
				glyphCount++;
			}
		}
		float width = style.Font->MeasureString(StringView(flat.data(), flat.size()), style.Scale, style.CharSpacing, style.LineSpacing).X;
		if (glyphCount == 0 || width <= 0.0f) {
			return style.CharSpacing;
		}
		float factor = 1.0f + float(glyphCount) * float(spacing - 1) / width;
		return style.CharSpacing * std::max(factor, 0.1f);
	}

	namespace Legacy
	{
		namespace
		{
			// Converts a sprite-palette index (as used by the canvas drawing functions) to an RGBA color with the given alpha
			static Colorf PaletteIndexToColor(std::uint8_t index, float alpha)
			{
				std::uint32_t c = ContentResolver::Get().GetPalettes()[index];
				return Colorf((c & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, ((c >> 16) & 0xFF) / 255.0f, alpha);
			}

			// Maps a JJ2 sprite blend mode + parameter to an alpha value for solid/canvas drawing (best effort: opaque
			// unless a translucent/blend mode supplies an explicit alpha)
			static float SpriteModeToAlpha(std::uint32_t mode, std::uint8_t param)
			{
				switch (mode) {
					case spriteType_BLENDNORMAL:
					// Random pixels as many as the parameter says, it looks like this from afar
					case spriteType_BLENDDISSOLVE:
						return param / 255.0f;
					case spriteType_TRANSLUCENT:
					case spriteType_TRANSLUCENTCOLOR:
					case spriteType_TRANSLUCENTPALSHIFT:
					case spriteType_TRANSLUCENTSINGLEHUE:
					case spriteType_TRANSLUCENTPLAYER:
					case spriteType_TRANSLUCENTMAPPING:
						return 0.5f;
					case spriteType_TRANSLUCENTTILE:
						// As translucent as the translucent tiles are drawn
						return Tiles::TileMap::TranslucentTileAlpha / 255.0f;
					case spriteType_GEM:
						// As measured in JJ2+, 3/4 of the gem and 1/4 of what's behind
						return 0.75f;
					case spriteType_INVISIBLE:
						return 0.0f;
					default:
						return 1.0f;
				}
			}

			// The color a rectangle of a color of the palette is drawn with in a sprite mode, a shadow darkens what's behind
			// it to a half whatever the color is (see DrawSpriteFrame())
			static Colorf SpriteModeToSolidColor(std::uint8_t color, std::uint32_t mode, std::uint8_t param)
			{
				if (mode == spriteType_GEM) {
					// The color of the gradient of the gem, a gem without one isn't drawn (see ContentResolver::GetGemColor())
					std::uint32_t c = ContentResolver::Get().GetGemColor(param, color);
					return Colorf((c & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, ((c >> 16) & 0xFF) / 255.0f,
						c != 0 ? SpriteModeToAlpha(mode, param) : 0.0f);
				}
				return (mode == spriteType_SHADOW ? Colorf(0.0f, 0.0f, 0.0f, 0.5f) : PaletteIndexToColor(color, SpriteModeToAlpha(mode, param)));
			}

			// How a rectangle in a sprite mode is blended with what's behind it, the parameter of a blend mode is how far it's
			// mixed over it
			static UI::BlendMode SpriteModeToBlendMode(std::uint32_t mode, std::uint8_t param, Colorf& color)
			{
				switch (mode) {
					case spriteType_BLENDLIGHTEN: return UI::BlendMode::Additive;
					case spriteType_BLENDMULTIPLY: color.A = param / 255.0f; return UI::BlendMode::Multiply;
					case spriteType_BLENDSCREEN: color.A = param / 255.0f; return UI::BlendMode::Screen;
					case spriteType_BLENDDIFFERENCE:
					case spriteType_BLENDEXCLUSION: color.A = param / 255.0f; return UI::BlendMode::Difference;
					default: return UI::BlendMode::Normal;
				}
			}

			// The copy of the scene the sprites of SPRITE::CHROMAKEY are keyed against, see ScriptWorldCanvas::OnDraw()
			struct KeyedDraw
			{
				Texture* Behind;
				Vector2f TargetSizeInv;
			};

#if defined(TILEMAP_LAYER_EFFECTS)
			// Draws only over the pixels of the copy of the key color, as SPRITE::CHROMAKEY of JJ2+
			static void DrawKeyedTexture(UI::Canvas* canvas, const KeyedDraw& keyed, const Texture& texture, Vector2f pos, std::uint16_t z,
				Vector2f size, const Vector4f& texCoords, const Colorf& color, float angle, std::int32_t paletteOffset, std::uint8_t keyIndex)
			{
				bool indexed = (paletteOffset >= 0);
				auto& resolver = ContentResolver::Get();
				Shader* shader = resolver.GetShader(indexed ? PrecompiledShader::SpriteChromaKeyPalette : PrecompiledShader::SpriteChromaKey);
				if (shader == nullptr) {
					canvas->DrawTexture(texture, pos, z, size, texCoords, color, UI::BlendMode::Normal, angle, paletteOffset);
					return;
				}

				RenderCommand* command = canvas->RentRenderCommand();
				Material& material = command->GetMaterial();
				if (material.SetShader(shader)) {
					material.ReserveUniformsDataMemory();
					command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
					if (auto* uniform = material.Uniform(Material::TextureUniformName)) {
						uniform->SetIntValue(0);
					}
					if (auto* uniform = material.Uniform("uTexturePalette")) {
						uniform->SetIntValue(1);
					}
					if (auto* uniform = material.Uniform("uTextureBehind")) {
						uniform->SetIntValue(2);
					}
				}
				material.SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha, BlendingFactor::One, BlendingFactor::OneMinusSrcAlpha);
				if (auto* uniform = material.Uniform("uTargetSizeInv")) {
					uniform->SetFloatValue(keyed.TargetSizeInv.X, keyed.TargetSizeInv.Y);
				}
				if (auto* uniform = material.Uniform("uKeyColor")) {
					// The copy may have fewer bits per channel than the palette, a channel within a step of them is the same color
					constexpr float KeyTolerance = (Texture::ColorTargetFormat == Texture::Format::RGB565 ? 1.5f / 31.0f : 1.5f / 255.0f);
					std::uint32_t c = resolver.GetPalettes()[keyIndex];
					uniform->SetFloatValue((c & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, ((c >> 16) & 0xFF) / 255.0f, KeyTolerance);
				}

				auto* instanceUniforms = command->GetInstanceUniforms();
				instanceUniforms->TexRect->SetFloatVector(texCoords.Data());
				instanceUniforms->SpriteSize->SetFloatVector(size.Data());
				instanceUniforms->Color->SetFloatVector(color.Data());
				if (indexed && instanceUniforms->PaletteOffset != nullptr) {
					instanceUniforms->PaletteOffset->SetFloatValue(float(paletteOffset));
				}

				// Turned about its center, as UI::Canvas::DrawTexture() turns a rectangle
				Matrix4x4f worldMatrix = Matrix4x4f::Translation(pos.X, pos.Y, 0.0f);
				if (std::abs(angle) > 0.01f) {
					worldMatrix.Translate(size.X * 0.5f, size.Y * 0.5f, 0.0f);
					worldMatrix.RotateZ(angle);
					worldMatrix.Translate(size.X * -0.5f, size.Y * -0.5f, 0.0f);
				}
				command->SetTransformation(worldMatrix);
				command->SetLayer(z);
				material.SetTexture(0, texture);
				if (indexed) {
					if (Texture* palette = resolver.GetPaletteTexture()) {
						material.SetTexture(1, *palette);
					}
				}
				material.SetTexture(2, *keyed.Behind);
				canvas->DrawRenderCommand(command);
			}
#endif

			// Draws a single animation frame of a resolved graphic onto a HUD canvas, following the HUD::DrawElement
			// pattern. The sprite is anchored at the frame's hotspot, optionally flipped (by `SPRITE::Direction` or a
			// negative scale), scaled and rotated (angle in JJ2 units where 1024 = a full turn). Indexed graphics draw
			// through the palette-remap shader against the live sprite palette (so they recolor with jjPalette), or the
			// row of the shared palette texture of the sprite mode (see LevelScriptLoader::GetSpritePaletteOffset()).
			// SPRITE::CHROMAKEY is keyed with @p keyed, it's drawn as usual without it. @p alphaScale fades the whole sprite.
			static void DrawSpriteFrame(UI::Canvas* canvas, std::uint16_t z, GenericGraphicResource* base, std::int32_t frame,
					float x, float y, std::int8_t direction, float scaleX, float scaleY, std::int32_t angle,
					std::uint32_t mode, std::uint8_t param, std::int32_t spritePaletteOffset, bool translucentFrame = false,
					std::int32_t firstRow = 0, std::int32_t rowCount = 0, const KeyedDraw* keyed = nullptr, float alphaScale = 1.0f)
			{
				if (canvas == nullptr || base == nullptr || base->TextureDiffuse == nullptr || base->FrameCount <= 0 || base->FrameConfiguration.X <= 0 ||
					mode == spriteType_INVISIBLE) {
					return;
				}
				if (frame < 0) {
					frame = 0;
				} else if (frame >= base->FrameCount) {
					frame = base->FrameCount - 1;
				}

				// The sign flips horizontally, the next bit flips vertically when it differs from the sign
				std::uint8_t directionBits = std::uint8_t(direction);
				bool flipX = ((directionBits & 0x80) != 0);
				bool flipY = (((directionBits & 0x80) != 0) != ((directionBits & 0x40) != 0));
				if (scaleX < 0.0f) { flipX = !flipX; scaleX = -scaleX; }
				if (scaleY < 0.0f) { flipY = true; scaleY = -scaleY; }

				Recti spriteRect = base->GetFrameRect(frame);
				if (rowCount > 0) {
					// Only a band of rows, where it is in the whole frame (see DrawSwingingVineFrame())
					firstRow = std::clamp<std::int32_t>(firstRow, 0, spriteRect.H);
					rowCount = std::min(rowCount, spriteRect.H - firstRow);
					if (rowCount <= 0) {
						return;
					}
					spriteRect.Y += firstRow;
					spriteRect.H = rowCount;
				} else {
					firstRow = 0;
				}
				Vector2f size(spriteRect.W * scaleX, spriteRect.H * scaleY);
				// Anchor the sprite at its hotspot, so the given coordinates are where the hotspot lands
				const Vector2i frameAnchor = base->GetFrameAnchor(frame, flipX, flipY);
				Vector2f pos(x - frameAnchor.X * scaleX, y + (firstRow - frameAnchor.Y) * scaleY);

				Vector2i texSize = base->TextureDiffuse->GetSize();
				const Recti& frameRect = spriteRect;
				float wFrac = (float)frameRect.W / texSize.X;
				float hFrac = (float)frameRect.H / texSize.Y;
				Vector4f texCoords(wFrac, (float)frameRect.X / texSize.X,
					hFrac, (float)frameRect.Y / texSize.Y);
				if (flipX) { texCoords.X = -wFrac; texCoords.Y += wFrac; }
				if (flipY) { texCoords.Z = -hFrac; texCoords.W += hFrac; }

				// Indexed sprites recolor via the shared palette texture; pre-baked RGBA sprites use -1
				bool indexed = ((base->Flags & GenericGraphicResourceFlags::Indexed) == GenericGraphicResourceFlags::Indexed);
				std::int32_t paletteOffset = (indexed ? spritePaletteOffset : -1);

				Shader* shader = nullptr;
				Colorf color;
				switch (mode) {
					case spriteType_SHADOW:
						// Darkens what's behind the shape of the sprite to a half (as measured in JJ2+), whatever its colors are
						color = Colorf(0.0f, 0.0f, 0.0f, 0.5f);
						break;
					case spriteType_SINGLECOLOR:
					case spriteType_TRANSLUCENTCOLOR:
						// The shape of the sprite in a color of the palette (as measured in JJ2+)
						shader = ContentResolver::Get().GetShader(indexed ? PrecompiledShader::SingleColorPalette : PrecompiledShader::SingleColor);
						color = PaletteIndexToColor(param, SpriteModeToAlpha(mode, param));
						break;
					case spriteType_TINTED:
						// Mixed with a color of the palette, as a layer of the mode is (see Tiles::LayerRendererType::Tinted)
						shader = ContentResolver::Get().GetShader(indexed ? PrecompiledShader::TintedPalette : PrecompiledShader::Tinted);
						color = PaletteIndexToColor(param, 1.0f);
						break;
					case spriteType_FROZEN:
						// As the game draws a frozen object (see Actors::ActorRendererType::FrozenMask), JJ2+ draws an ice
						// block of its own - the color is the size of a texel and how frozen it is
						shader = ContentResolver::Get().GetShader(indexed ? PrecompiledShader::FrozenMaskPalette : PrecompiledShader::FrozenMask);
						color = Colorf(1.0f / texSize.X, 1.0f / texSize.Y, 1.0f, 1.0f);
						break;
					default:
						break;
				}
				UI::BlendMode blending = (mode == spriteType_BLENDLIGHTEN || mode == spriteType_NEONGLOW ? UI::BlendMode::Additive : UI::BlendMode::Normal);
				if (shader == nullptr && (mode == spriteType_BLENDDIFFERENCE || mode == spriteType_BLENDEXCLUSION)) {
					// The colors scaled by the parameter, the blending takes no alpha (a white sprite gives the negative)
					float level = param / 255.0f;
					color = Colorf(level, level, level, 1.0f);
					blending = UI::BlendMode::Difference;
				} else if (shader == nullptr && mode == spriteType_BRIGHTNESS) {
					// The colors scaled by param/128, as a layer of the mode is
					float level = param / 128.0f;
					color = Colorf(level, level, level, 1.0f);
				} else if (shader == nullptr && mode != spriteType_SHADOW) {
					// Also where the backend has no such shader
					color = Colorf(1.0f, 1.0f, 1.0f, SpriteModeToAlpha(mode, param));
				}
				if (translucentFrame && mode != spriteType_NORMAL && mode != spriteType_SHADOW) {
					// A `transparent` frame is translucent only in SPRITE::NORMAL in JJ2+ (bullets drawn in
					// SINGLEHUE stay opaque), its pixels have less alpha in the graphics
					color.A *= 255.0f / float(AnimationTables::TranslucentFrameAlpha);
				}
				color.A *= alphaScale;

				// JJ2 turns a sprite counter-clockwise about its hotspot (a puppet hung on strings turns so, from the
				// hotspot at the end of the string), the canvas turns the other way about the middle of the quad
				float angleRad = -angle * fTwoPi / 1024.0f;
				if (angle != 0) {
					Vector2f fromMiddle = Vector2f(frameAnchor.X * scaleX, frameAnchor.Y * scaleY) - size * 0.5f;
					float c = std::cos(angleRad), s = std::sin(angleRad);
					pos += fromMiddle - Vector2f(fromMiddle.X * c - fromMiddle.Y * s, fromMiddle.X * s + fromMiddle.Y * c);
				}
#if defined(TILEMAP_LAYER_EFFECTS)
				if (mode == spriteType_CHROMAKEY && keyed != nullptr) {
					DrawKeyedTexture(canvas, *keyed, *base->TextureDiffuse.get(), pos, z, size, texCoords, color, angleRad, paletteOffset, param);
					return;
				}
#endif
				// NEONGLOW adds the brightness of its row of the palette to what's behind (see GetSpritePaletteOffset())
				canvas->DrawTexture(*base->TextureDiffuse.get(), pos, z, size, texCoords, color, blending, angleRad, paletteOffset, shader);
			}

			// Returns where a sprite drawn in the level covers, turned ones by the circle about the hotspot through its corners
			static AABBf GetSpriteDrawBounds(const ScriptWorldCanvas::SpriteDraw& draw, Vector2f anchor)
			{
				GenericGraphicResource* base = draw.Graphics;
				float x = anchor.X + draw.X, y = anchor.Y + draw.Y;
				if (base == nullptr || base->FrameCount <= 0 || base->FrameConfiguration.X <= 0) {
					return AABBf(x, y, x, y);
				}
				std::int32_t frame = std::clamp<std::int32_t>(draw.Cell, 0, base->FrameCount - 1);
				std::uint8_t directionBits = std::uint8_t(draw.Direction);
				bool flipX = (((directionBits & 0x80) != 0) != (draw.ScaleX < 0.0f));
				bool flipY = ((((directionBits & 0x80) != 0) != ((directionBits & 0x40) != 0)) != (draw.ScaleY < 0.0f));
				float scaleX = std::abs(draw.ScaleX), scaleY = std::abs(draw.ScaleY);
				Recti rect = base->GetFrameRect(frame);
				Vector2i frameAnchor = base->GetFrameAnchor(frame, flipX, flipY);
				float left = x - frameAnchor.X * scaleX, top = y - frameAnchor.Y * scaleY;
				float right = left + rect.W * scaleX, bottom = top + rect.H * scaleY;
				if (draw.Angle != 0) {
					float radius = std::sqrt(std::max((x - left) * (x - left), (right - x) * (right - x)) +
						std::max((y - top) * (y - top), (bottom - y) * (bottom - y)));
					return AABBf(x - radius, y - radius, x + radius, y + radius);
				}
				return AABBf(left, top, right, bottom);
			}

			// Draws a frame as a swinging vine, its rows from the top at the position down (the frame repeats), the hotspot
			// centers it only horizontally. As measured in JJ2+, each row is moved sideways by curvature * row^2 / 2^22 and
			// the vine is a row shorter for every 2048 of the curvature.
			static void DrawSwingingVineFrame(UI::Canvas* canvas, std::uint16_t z, GenericGraphicResource* base, std::int32_t frame,
				float x, float y, std::int32_t length, std::int32_t curvature, std::uint32_t mode, std::uint8_t param,
				std::int32_t spritePaletteOffset, bool translucentFrame)
			{
				constexpr std::int32_t BandHeight = 2;
				// Much longer than any view, each band is a sprite of its own
				constexpr std::int32_t MaxLength = 4096;
				curvature = std::clamp<std::int32_t>(curvature, -(1 << 24), 1 << 24);
				length = std::min(length, MaxLength) - (std::abs(curvature) >> 11);
				if (base == nullptr || base->FrameCount <= 0 || length <= 0) {
					return;
				}
				frame = std::clamp<std::int32_t>(frame, 0, base->FrameCount - 1);
				std::int32_t frameHeight = base->GetFrameRect(frame).H;
				if (frameHeight <= 0) {
					return;
				}
				float anchorY = float(base->GetFrameAnchor(frame, false, false).Y);
				std::int32_t row = 0;
				while (row < length) {
					std::int32_t sourceRow = row % frameHeight;
					std::int32_t count = std::min(std::min(BandHeight, length - row), frameHeight - sourceRow);
					float middle = row + count * 0.5f;
					float shift = float(curvature) * middle * middle / 4194304.0f;
					DrawSpriteFrame(canvas, z, base, frame, x + shift, y + float(row - sourceRow) + anchorY, 0, 1.0f, 1.0f, 0,
						mode, param, spritePaletteOffset, translucentFrame, sourceRow, count);
					row += count;
				}
			}

			// Draws a tile of a value as JJ2+ has it (with TILE::HFLIPPED, VFLIPPED and ANIMATED) with its top left corner at
			// the position, only a quarter of it for a `TILE::Quadrant` other than ALLQUADRANTS (4), at its place in the tile
			static void DrawTileQuad(UI::Canvas* canvas, std::uint16_t z, Tiles::TileMap* tileMap, std::uint16_t tile,
				std::uint32_t quadrant, float x, float y)
			{
				if (canvas == nullptr || tileMap == nullptr) {
					return;
				}
				std::int32_t tileId = (tile & Tiles::TileMap::TileIndexMask);
				if ((tile & Tiles::TileMap::TileFlagAnimated) != 0) {
					tileId += tileMap->GetStaticTileCount();
				}
				if (tileId == 0) {
					return;
				}
				Tiles::LayerTileFlags flags = Tiles::LayerTileFlags::None;
				if ((tile & Tiles::TileMap::TileFlagFlipX) != 0) {
					flags |= Tiles::LayerTileFlags::FlipX;
				}
				if ((tile & Tiles::TileMap::TileFlagFlipY) != 0) {
					flags |= Tiles::LayerTileFlags::FlipY;
				}

				Texture* texture;
				Vector4f texCoords;
				bool indexed;
				if (!tileMap->GetTileQuad(tileId, flags, texture, texCoords, indexed)) {
					return;
				}

				constexpr float TileSize = float(Tiles::TileSet::DefaultTileSize);
				Vector2f size(TileSize, TileSize);
				if (quadrant < 4) {
					float qx = float(quadrant & 1), qy = float(quadrant >> 1);
					texCoords.Y += texCoords.X * 0.5f * qx;
					texCoords.X *= 0.5f;
					texCoords.W += texCoords.Z * 0.5f * qy;
					texCoords.Z *= 0.5f;
					x += TileSize * 0.5f * qx;
					y += TileSize * 0.5f * qy;
					size = Vector2f(TileSize * 0.5f, TileSize * 0.5f);
				}
				canvas->DrawTexture(*texture, Vector2f(x, y), z, size, texCoords, Colorf::White, UI::BlendMode::Normal, 0.0f, indexed ? 0 : -1);
			}
		}

		void jjTEXTAPPEARANCE::constructor(void* self)
		{
			auto* appearance = new(self) jjTEXTAPPEARANCE{};
			appearance->spacing = 1;
		}
		// As JJ2+ makes an appearance of STRING::Mode - BOUNCE moves the letters up and down, SPIN around, RIGHTALIGN aligns it,
		// the characters 1 pixel apart (measured)
		static void ApplyStringMode(jjTEXTAPPEARANCE& appearance, std::uint32_t mode)
		{
			appearance.spacing = 1;
			appearance.xAmp = (mode == 4 ? 1 : 0);
			appearance.yAmp = (mode == 3 || mode == 4 ? 1 : 0);
			appearance.align = (mode == 2 ? jjTEXTAPPEARANCE::align_RIGHT : jjTEXTAPPEARANCE::align_DEFAULT);
			appearance.newline = (mode == 4 ? jjTEXTAPPEARANCE::ch_SPECIAL : jjTEXTAPPEARANCE::ch_HIDE);
		}

		void jjTEXTAPPEARANCE::constructorMode(std::uint32_t mode, void* self)
		{
			auto* appearance = new(self) jjTEXTAPPEARANCE{};
			ApplyStringMode(*appearance, mode);
		}

		jjTEXTAPPEARANCE& jjTEXTAPPEARANCE::operator=(std::uint32_t other)
		{
			ApplyStringMode(*this, other);
			return *this;
		}

		UI::Canvas* ScriptViewCanvas::BeginView(RenderQueue& renderQueue)
		{
			std::uint32_t frame = theApplication().GetFrameCount();
			if (_viewFrame != frame) {
				_viewFrame = frame;
				_viewCount = 0;
			}
			std::uint32_t index = _viewCount++;
			if (index == 0) {
				Canvas::OnDraw(renderQueue);
				return this;
			}
			if (index > _viewCanvases.size()) {
				_viewCanvases.push_back(std::make_unique<UI::Canvas>());
			}
			UI::Canvas* canvas = _viewCanvases[index - 1].get();
			canvas->OrderedDraws = OrderedDraws;
			canvas->BatchedDraws = BatchedDraws;
			canvas->AnimTime = AnimTime;
			canvas->OnDraw(renderQueue);
			return canvas;
		}

		void ScriptWorldCanvas::AddSprite(SpriteDraw draw)
		{
			if (_sprites.size() >= MaxDraws) {
				return;
			}
			// One that follows an object is drawn where the object is
			if (draw.Anchor == nullptr) {
				draw.X += DrawShift.X;
				draw.Y += DrawShift.Y;
			} else {
				draw.AnchorStart = draw.Anchor->GetPos();
			}
			draw.PlayerID = DrawPlayerID;
			_sprites.push_back(draw);
		}

		void ScriptWorldCanvas::ReleaseAnchor(const Actors::ActorBase* actor)
		{
			for (SpriteDraw& draw : _sprites) {
				if (draw.Anchor == actor) {
					draw.Anchor = nullptr;
					draw.X += draw.AnchorStart.X;
					draw.Y += draw.AnchorStart.Y;
				}
			}
		}

		bool ScriptWorldCanvas::OnDraw(RenderQueue& renderQueue)
		{
			UI::Canvas* canvas = BeginView(renderQueue);
			ScriptPhaseTimer timer(ScriptPhase::Draw);

			const Actors::Player* viewPlayer = (EffectsOwner != nullptr ? EffectsOwner->GetPlayerOfView(RenderResources::GetCurrentViewport()) : nullptr);
			std::int32_t viewPlayerID = (viewPlayer != nullptr && Owner != nullptr ? Owner->GetScriptPlayerID(viewPlayer) : -1);
			auto isHidden = [viewPlayerID](std::int8_t playerID) {
				return (playerID >= 0 && viewPlayerID >= 0 && playerID != viewPlayerID);
			};

			for (const SolidDraw& draw : _solids) {
				if (isHidden(draw.PlayerID)) {
					continue;
				}
				Colorf color = SpriteModeToSolidColor(draw.Color, draw.Mode, draw.Param);
				UI::BlendMode blending = SpriteModeToBlendMode(draw.Mode, draw.Param, color);
				canvas->DrawSolid(Vector2f(draw.X, draw.Y), draw.Z, Vector2f(draw.Width, draw.Height), color, blending, draw.Angle);
			}
			for (const TileDraw& draw : _tiles) {
				if (isHidden(draw.PlayerID)) {
					continue;
				}
				DrawTileQuad(canvas, draw.Z, draw.TileMap, draw.Tile, draw.Quadrant, draw.X, draw.Y);
			}

			// SPRITE::CHROMAKEY goes a depth past what it overlaps on its layer, where the scene is copied for it
			const KeyedDraw* keyed = nullptr;
#if defined(TILEMAP_LAYER_EFFECTS)
			constexpr std::uint16_t MaxKeyedSteps = 4;
			struct KeyedEntry {
				std::uint16_t Z;
				std::uint16_t Step;
				AABBf Bounds;
			};
			SmallVector<KeyedEntry, 16> keyedEntries;
			bool anyKeyed = false;
			KeyedDraw keyedDraw;
			const Viewport* view = RenderResources::GetCurrentViewport();
			Tiles::LayerEffectsTarget* effects = (EffectsOwner != nullptr && view != nullptr ? EffectsOwner->GetLayerEffectsTarget(view) : nullptr);
			if (effects != nullptr && effects->View != nullptr && effects->BehindCopy != nullptr && effects->CopyPasses != 0) {
				const Vector2i targetSize = view->GetSize();
				keyedDraw.Behind = effects->BehindCopy;
				keyedDraw.TargetSizeInv = Vector2f(targetSize.X > 0 ? 1.0f / targetSize.X : 0.0f, targetSize.Y > 0 ? 1.0f / targetSize.Y : 0.0f);
				keyed = &keyedDraw;
			}
#endif
			// Farther than an object moves between two ticks of the script, it was moved there (a warp, a respawn)
			constexpr float MaxAnchorFollow = 64.0f;
			for (const SpriteDraw& draw : _sprites) {
				if (isHidden(draw.PlayerID)) {
					continue;
				}
				// Following the object in every frame, not only in the ticks of the script (a player drawn by `onPlayerDraw()`),
				// but not where it was moved to, that's drawn by the next tick
				Vector2f anchor = Vector2f::Zero;
				if (draw.Anchor != nullptr) {
					anchor = draw.Anchor->GetPos();
					if ((anchor - draw.AnchorStart).SqrLength() > MaxAnchorFollow * MaxAnchorFollow) {
						anchor = draw.AnchorStart;
					}
				}
				// In whole pixels as the objects of the game and JJ2+, a sprite following a player isn't blurred between them
				anchor = Vector2f(std::round(anchor.X + draw.X), std::round(anchor.Y + draw.Y)) - Vector2f(draw.X, draw.Y);
				std::uint16_t z = draw.Z;
#if defined(TILEMAP_LAYER_EFFECTS)
				bool isKeyed = (draw.Mode == spriteType_CHROMAKEY && draw.VineLength <= 0);
				if (keyed != nullptr && (isKeyed || anyKeyed)) {
					// A keyed sprite sees everything drawn under it before (the eye over the pupil), the others stay over it
					AABBf bounds = GetSpriteDrawBounds(draw, anchor);
					std::uint16_t step = (isKeyed ? 1 : 0);
					for (const KeyedEntry& entry : keyedEntries) {
						if (entry.Z == draw.Z && entry.Bounds.Overlaps(bounds)) {
							step = std::max<std::uint16_t>(step, std::uint16_t(entry.Step + (isKeyed ? 1 : 0)));
						}
					}
					step = std::min<std::uint16_t>(step, MaxKeyedSteps);
					if (isKeyed) {
						anyKeyed = true;
						effects->View->RequestSplit(std::uint16_t(draw.Z + step), effects->CopyPasses);
					}
					if (step > 0) {
						keyedEntries.push_back(KeyedEntry { draw.Z, step, bounds });
						z = std::uint16_t(draw.Z + step);
					}
				}
#endif
				if (draw.VineLength > 0) {
					DrawSwingingVineFrame(canvas, z, draw.Graphics, draw.Cell, anchor.X + draw.X, anchor.Y + draw.Y, draw.VineLength,
						draw.VineCurvature, draw.Mode, draw.Param, draw.PaletteOffset, draw.TranslucentFrame);
					continue;
				}
				DrawSpriteFrame(canvas, z, draw.Graphics, draw.Cell, anchor.X + draw.X, anchor.Y + draw.Y, draw.Direction, draw.ScaleX,
					draw.ScaleY, draw.Angle, draw.Mode, draw.Param, draw.PaletteOffset, draw.TranslucentFrame, 0, 0, keyed);
			}
			for (const TextDraw& draw : _texts) {
				if (isHidden(draw.PlayerID)) {
					continue;
				}
				// Where the HUD puts text of the size against the position (see jjCANVAS::DrawScriptText())
				ScriptTextStyle style = GetScriptTextStyle(draw.Size);
				if (style.Font != nullptr) {
					std::int32_t charOffset = 0;
					style.Font->DrawString(canvas, draw.Text, charOffset, draw.X, draw.Y + style.OffsetY, draw.Z, UI::Alignment::TopLeft,
						draw.Color, style.Scale, 0.0f, 0.0f, 0.0f, 0.0f, style.CharSpacing, style.LineSpacing);
				}
			}
			return true;
		}

		bool ScriptLayerCanvas::OnDraw(RenderQueue& renderQueue)
		{
			_owner->OnDrawLayers(BeginView(renderQueue));
			return true;
		}

		jjCANVAS::jjCANVAS(UI::Canvas* target, Vector2f offset, float width, std::uint16_t* drawCount, std::uint16_t firstLayer, std::uint16_t lastLayer)
			: Target(target), Offset(offset), Width(width), DrawCount(drawCount), FirstLayer(firstLayer), LastLayer(lastLayer)
		{
		}

		float jjCANVAS::GetTextX(std::int32_t xPixel, float textWidth) const
		{
			float x;
			if (xPixel >= 0xC000) {
				x = Width - float(xPixel - 0x10000) - textWidth;
			} else if (xPixel >= 0x4000) {
				x = std::round((Width - textWidth) * 0.5f) + float(xPixel - 0x8000);
			} else {
				x = float(xPixel);
			}
			return x + Offset.X;
		}

		std::uint16_t jjCANVAS::NextLayer()
		{
			// Commands of the same layer are drawn in no particular order, so every draw gets a layer of its own, the draws
			// past the last layer stay on it
			std::uint16_t index = (DrawCount != nullptr ? std::min<std::uint16_t>((*DrawCount)++, std::uint16_t(LastLayer - FirstLayer)) : 0);
			return std::uint16_t(FirstLayer + index);
		}

		void jjCANVAS::DrawPixel(std::int32_t xPixel, int32_t yPixel, std::uint8_t color, std::uint32_t mode, std::uint8_t param)
		{
			if (Target == nullptr) {
				return;
			}
			Colorf c = SpriteModeToSolidColor(color, mode, param);
			UI::BlendMode blending = SpriteModeToBlendMode(mode, param, c);
			Target->DrawSolid(Vector2f((float)xPixel, (float)yPixel) + Offset, NextLayer(), Vector2f(1.0f, 1.0f), c, blending);
		}
		void jjCANVAS::DrawRectangle(std::int32_t xPixel, int32_t yPixel, int32_t width, int32_t height, std::uint8_t color, std::uint32_t mode, std::uint8_t param)
		{
			if (Target == nullptr) {
				return;
			}
			if (mode == spriteType_BLENDDISSOLVE) {
				auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
				std::int32_t paletteOffset;
				if (Texture* noise = owner->GetDissolveNoise(color, param, paletteOffset)) {
					// Other pixels in every tick, as JJ2+ picks them at random every time
					Vector2i noiseSize = noise->GetSize();
					std::uint32_t tick = std::uint32_t(owner->GetGameTick());
					Vector4f texCoords(float(width) / noiseSize.X, float((tick * 37u) % 64u) / 64.0f,
						float(height) / noiseSize.Y, float((tick * 23u) % 64u) / 64.0f);
					Target->DrawTexture(*noise, Vector2f((float)xPixel, (float)yPixel) + Offset, NextLayer(),
						Vector2f((float)width, (float)height), texCoords, Colorf::White, UI::BlendMode::Normal, 0.0f, paletteOffset);
					return;
				}
			}
			Colorf c = SpriteModeToSolidColor(color, mode, param);
			UI::BlendMode blending = SpriteModeToBlendMode(mode, param, c);
			Target->DrawSolid(Vector2f((float)xPixel, (float)yPixel) + Offset, NextLayer(), Vector2f((float)width, (float)height), c, blending);
		}
		void jjCANVAS::DrawSprite(std::int32_t xPixel, int32_t yPixel, int32_t setID, std::uint8_t animation, std::uint8_t frame, int8_t direction, std::uint32_t mode, std::uint8_t param)
		{
			auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			if (DrawMissingFontCharacter(xPixel, yPixel, setID, animation, frame, mode, param)) {
				return;
			}
			std::int32_t cell = 0;
			bool translucent;
			auto* base = owner->GetAnimationTables().ResolveSprite(setID, animation, frame, cell, &translucent);
			DrawSpriteFrame(Target, NextLayer(), base, cell,
				xPixel + Offset.X, yPixel + Offset.Y, direction, 1.0f, 1.0f, 0, mode, param, owner->GetSpritePaletteOffset(mode, param), translucent);
		}
		void jjCANVAS::DrawCurFrameSprite(std::int32_t xPixel, int32_t yPixel, std::uint32_t sprite, int8_t direction, std::uint32_t mode, std::uint8_t param)
		{
			auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			std::int32_t cell = 0;
			bool translucent;
			auto* base = owner->GetAnimationTables().ResolveFrame(sprite, cell, &translucent);
			DrawSpriteFrame(Target, NextLayer(), base, cell,
				xPixel + Offset.X, yPixel + Offset.Y, direction, 1.0f, 1.0f, 0, mode, param, owner->GetSpritePaletteOffset(mode, param), translucent);
		}
		void jjCANVAS::DrawResizedSprite(std::int32_t xPixel, int32_t yPixel, int32_t setID, std::uint8_t animation, std::uint8_t frame, float xScale, float yScale, std::uint32_t mode, std::uint8_t param)
		{
			auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			std::int32_t cell = 0;
			bool translucent;
			auto* base = owner->GetAnimationTables().ResolveSprite(setID, animation, frame, cell, &translucent);
			DrawSpriteFrame(Target, NextLayer(), base, cell,
				xPixel + Offset.X, yPixel + Offset.Y, 1, xScale, yScale, 0, mode, param, owner->GetSpritePaletteOffset(mode, param), translucent);
		}
		void jjCANVAS::DrawResizedCurFrameSprite(std::int32_t xPixel, int32_t yPixel, std::uint32_t sprite, float xScale, float yScale, std::uint32_t mode, std::uint8_t param)
		{
			auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			std::int32_t cell = 0;
			bool translucent;
			auto* base = owner->GetAnimationTables().ResolveFrame(sprite, cell, &translucent);
			DrawSpriteFrame(Target, NextLayer(), base, cell,
				xPixel + Offset.X, yPixel + Offset.Y, 1, xScale, yScale, 0, mode, param, owner->GetSpritePaletteOffset(mode, param), translucent);
		}
		void jjCANVAS::DrawTransformedSprite(std::int32_t xPixel, int32_t yPixel, int32_t setID, std::uint8_t animation, std::uint8_t frame, int32_t angle, float xScale, float yScale, std::uint32_t mode, std::uint8_t param)
		{
			auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			std::int32_t cell = 0;
			bool translucent;
			auto* base = owner->GetAnimationTables().ResolveSprite(setID, animation, frame, cell, &translucent);
			DrawSpriteFrame(Target, NextLayer(), base, cell,
				xPixel + Offset.X, yPixel + Offset.Y, 1, xScale, yScale, angle, mode, param, owner->GetSpritePaletteOffset(mode, param), translucent);
		}
		void jjCANVAS::DrawTransformedCurFrameSprite(std::int32_t xPixel, int32_t yPixel, std::uint32_t sprite, int32_t angle, float xScale, float yScale, std::uint32_t mode, std::uint8_t param)
		{
			auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			std::int32_t cell = 0;
			bool translucent;
			auto* base = owner->GetAnimationTables().ResolveFrame(sprite, cell, &translucent);
			DrawSpriteFrame(Target, NextLayer(), base, cell,
				xPixel + Offset.X, yPixel + Offset.Y, 1, xScale, yScale, angle, mode, param, owner->GetSpritePaletteOffset(mode, param), translucent);
		}
		void jjCANVAS::DrawSwingingVine(std::int32_t xPixel, int32_t yPixel, std::uint32_t sprite, int32_t length, int32_t curvature, std::uint32_t mode, std::uint8_t param)
		{
			auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			std::int32_t cell = 0;
			bool translucent;
			auto* base = owner->GetAnimationTables().ResolveFrame(sprite, cell, &translucent);
			DrawSwingingVineFrame(Target, NextLayer(), base, cell, xPixel + Offset.X, yPixel + Offset.Y, length, curvature,
				mode, param, owner->GetVinePaletteOffset(mode, param), translucent);
		}

		void jjCANVAS::ExternalDrawTile(std::int32_t xPixel, int32_t yPixel, std::uint16_t tile, std::uint32_t tileQuadrant)
		{
			auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			DrawTileQuad(Target, NextLayer(), owner->GetLevelHandler()->TileMap(), tile, tileQuadrant, xPixel + Offset.X, yPixel + Offset.Y);
		}
		
		// The color of text drawn in a sprite mode, the font is drawn in its own colors only in the ordinary modes
		// Whether text in a sprite mode is added to what's behind it on canvases, see DrawScriptText()
		static bool IsAdditiveTextMode(std::uint32_t mode) {
			return (mode == spriteType_BLENDLUMINANCE || mode == spriteType_NEONGLOW);
		}

		static Colorf GetTextColor(std::uint32_t mode, std::uint8_t param) {
			// Gray as bright as the glyph through the colorizing shader of the font (1.5x the glyph times 1 + (c - 0.5) * 4)
			constexpr float GlyphLevel = 0.5f - (1.0f - 1.0f / 1.5f) * 0.25f;
			switch (mode) {
				case spriteType_TRANSLUCENT:
				case spriteType_TRANSLUCENTTILE:
					return UI::Font::TransparentDefaultColor;
				case spriteType_BLENDLUMINANCE: {
					// The brightness of the font in the colors of what's behind it, mostly the dark boxes scripts draw text
					// on - gray as bright as the glyph (see SPRITE::BRIGHTNESS below), added to what's behind on canvases (see
					// DrawScriptText()), the parameter is the opacity (the shader takes alpha as 1 + (a - 0.5) * 4)
					return Colorf(GlyphLevel, GlyphLevel, GlyphLevel, 0.25f + 0.25f * (param / 255.0f));
				}
				case spriteType_NEONGLOW: {
					// Half of the brightness of the glyph in the channels of the parameter (see ContentResolver::BuildNeonGlowPalette()),
					// the whole glyph at half opacity is the same once added; where it can't be added, it's a half blend
					static constexpr std::uint8_t ChannelMasks[] = { 0b001, 0b010, 0b100, 0b101, 0b110, 0b011, 0b111 };
					std::uint8_t mask = ChannelMasks[std::min<std::uint8_t>(param, 6)];
					return Colorf((mask & 0b001) != 0 ? GlyphLevel : 0.25f, (mask & 0b010) != 0 ? GlyphLevel : 0.25f,
						(mask & 0b100) != 0 ? GlyphLevel : 0.25f, 0.375f);
				}
				case spriteType_BLENDNORMAL:
				case spriteType_BLENDDARKEN:
				case spriteType_BLENDLIGHTEN:
				case spriteType_BLENDHUE:
				case spriteType_BLENDSATURATION:
				case spriteType_BLENDCOLOR:
				case spriteType_BLENDMULTIPLY:
				case spriteType_BLENDSCREEN:
				case spriteType_BLENDDISSOLVE:
				case spriteType_BLENDOVERLAY:
				case spriteType_BLENDHARDLIGHT:
				case spriteType_BLENDSOFTLIGHT:
				case spriteType_BLENDDIFFERENCE:
				case spriteType_BLENDDODGE:
				case spriteType_BLENDBURN:
				case spriteType_BLENDEXCLUSION: {
					// The parameter of every blend mode is the opacity, the font can't be mixed with what's behind otherwise
					Colorf color = UI::Font::DefaultColor;
					color.A = param / 255.0f;
					return color;
				}
				case spriteType_SINGLECOLOR:
					// Black is drawn as the shadow of text, as the shadows scripts draw with it are
					return PaletteIndexToColor(param, 1.0f);
				case spriteType_SINGLEHUE:
					// The font tinted by the middle of the gradient of 8 entries
					return PaletteIndexToColor(std::uint8_t(param + 4), 1.0f);
				case spriteType_SHADOW:
					return Colorf(0.0f, 0.0f, 0.0f, 0.5f);
				case spriteType_BRIGHTNESS: {
					// The font times param/128, through the colorizing shader of the font: gray (1.5x the glyph) times
					// 1 + (color - 0.5) * 4, alpha 0.5 keeps that of the glyph
					float level = 0.5f + ((param / 128.0f) / 1.5f - 1.0f) * 0.25f;
					return Colorf(level, level, level, 0.5f);
				}
				default:
					return UI::Font::DefaultColor;
			}
		}

		bool jjCANVAS::DrawMissingFontCharacter(std::int32_t xPixel, std::int32_t yPixel, std::int32_t setID, std::uint8_t animation, std::uint8_t frame,
			std::uint32_t mode, std::uint8_t param) {
			// A character of the font of the original without an image, such as ∞ (127) that only the font of JJ2+ has (see
			// AnimationTables::ResolveSet()), is drawn in the font of the game, in the size of the animation (as STRING::Size)
			auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			if (setID != AnimationTables::GetSetID(mFONT, owner->IsTSF()) || animation > 2 || frame == 0 || frame > 127 - 32) {
				return false;
			}
			auto& tables = owner->GetAnimationTables();
			std::uint32_t frameCount, firstFrame;
			Recti frameRect, pixelBounds;
			if (!tables.GetAnimationFrames(tables.GetFirstAnim(setID) + animation, frameCount, firstFrame) || frame >= frameCount ||
				(tables.GetFrameBounds(firstFrame + frame, frameRect, pixelBounds) && pixelBounds.W > 0)) {
				return false;
			}
			ScriptTextStyle style = GetScriptTextStyle(animation);
			if (Target == nullptr || style.Font == nullptr) {
				return false;
			}
			char ch = char(frame + 32);
			StringView text = (ch == 127 ? "∞"_s : StringView(&ch, 1));
			std::int32_t charOffset = 0;
			// A character of a string is drawn 10 pixels higher than the frame drawn as a sprite (see drawString())
			Target->AdditiveText = IsAdditiveTextMode(mode);
			style.Font->DrawString(Target, text, charOffset, xPixel + Offset.X, yPixel + Offset.Y + 10.0f + style.OffsetY, NextLayer(),
				UI::Alignment::TopLeft, GetTextColor(mode, param), style.Scale, 0.0f, 0.0f, 0.0f, 0.0f, style.CharSpacing, style.LineSpacing);
			Target->AdditiveText = false;
			return true;
		}

		void jjCANVAS::DrawTextBasicSize(std::int32_t xPixel, int32_t yPixel, const String& text, std::uint32_t size, std::uint32_t mode, std::uint8_t param) {
			// The mode is STRING::Mode here, PALSHIFT shifts the colors of the font by the parameter
			DrawScriptText(xPixel, yPixel, text, size, mode, mode == 5 ? std::uint32_t(spriteType_PALSHIFT) : std::uint32_t(spriteType_NORMAL), param);
		}
		void jjCANVAS::DrawTextExtSize(std::int32_t xPixel, int32_t yPixel, const String& text, std::uint32_t size, const jjTEXTAPPEARANCE& appearance, std::uint8_t param1, std::uint32_t mode, std::uint8_t param) {
			// Only how the letters move and the alignment are taken of the appearance (see jjTEXTAPPEARANCE::constructorMode())
			std::uint32_t stringMode = (appearance.xAmp != 0 && appearance.yAmp != 0 ? 4 : (appearance.yAmp != 0 ? 3 : 0));
			DrawScriptText(xPixel, yPixel, text, size, stringMode, mode, param, appearance.newline == jjTEXTAPPEARANCE::ch_SPECIAL, appearance.spacing,
				appearance.align);
		}
		void jjCANVAS::DrawScriptText(std::int32_t xPixel, std::int32_t yPixel, const String& text, std::uint32_t size, std::uint32_t stringMode,
			std::uint32_t spriteMode, std::uint8_t param, bool newLines, std::int32_t spacing, jjTEXTAPPEARANCE::align_ align) {
			if (stringMode == 2) {
				align = jjTEXTAPPEARANCE::align_RIGHT;
			}
			ScriptTextStyle style = GetScriptTextStyle(size);
			if (Target == nullptr || style.Font == nullptr) {
				return;
			}
			Colorf color = GetTextColor(spriteMode, param);
			// As the menus of the game move the letters of a selected item
			float angleOffset = 0.0f, varianceX = 0.0f, varianceY = 0.0f, speed = 0.0f;
			switch (stringMode) {
				case 1: // DARK
					color = Colorf(0.54f, 0.44f, 0.34f, 0.5f);
					break;
				case 3: // BOUNCE
					angleOffset = 0.7f; varianceY = 1.1f; speed = 0.4f;
					break;
				case 4: // SPIN
					angleOffset = 0.7f; varianceX = 1.1f; varianceY = 1.1f; speed = 0.4f;
					break;
			}
			auto recode = [stringMode, newLines](StringView part) {
				return (stringMode == 4 ? Compatibility::JJ2Strings::RecodeString(part) : Compatibility::JJ2Strings::RecodeScriptString(part, false, newLines));
			};
			if (spacing != 1) {
				style.CharSpacing = GetAppearanceCharSpacing(style, recode(text), spacing);
			}

			// A character whose frame of the font of the original a script replaced is drawn as that frame, as JJ2+ draws all
			// of them so (SwitchTestV2 makes `$` to `(` the stars of its par times), the rest in the font of the game; the
			// colors start again after each such character
			auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			auto& tables = owner->GetAnimationTables();
			std::int32_t fontSetID = AnimationTables::GetSetID(mFONT, owner->IsTSF());
			// STRING::Size is the animation of the font itself, MEDIUM 0, SMALL 1, LARGE 2
			std::uint32_t fontAnim = (size <= 2 ? size : 0);
			struct Piece {
				String Text;
				std::int32_t Frame;
				float Width;
			};
			SmallVector<Piece, 1> pieces;
			// `^` is ∞ (`x^` is infinite ammo), JJ2+ draws it as the character 127 of its font - the one of the medium font of
			// the game is a small wave
			std::int32_t infinityFrame = -1;
			std::uint32_t frameCount, firstFrame;
			if (tables.GetAnimationFrames(tables.GetFirstAnim(fontSetID) + fontAnim, frameCount, firstFrame) && std::uint32_t(127 - 32) < frameCount) {
				infinityFrame = std::int32_t(firstFrame + (127 - 32));
			}
			std::size_t start = 0;
			for (std::size_t i = 0; i <= text.size(); i++) {
				std::int32_t frame = (i < text.size() && std::uint8_t(text[i]) >= 32 ? tables.FindChangedFrame(fontSetID, fontAnim, std::uint8_t(text[i]) - 32) : -1);
				if (frame < 0 && i < text.size() && text[i] == '^') {
					frame = infinityFrame;
				}
				if (frame < 0 && i < text.size()) {
					continue;
				}
				if (i > start) {
					String part = recode(text.slice(start, i));
					float width = style.Font->MeasureString(part, style.Scale, style.CharSpacing, style.LineSpacing).X;
					pieces.push_back(Piece{ Death::move(part), -1, width });
				}
				if (frame >= 0) {
					Recti frameRect, pixelBounds;
					tables.GetFrameBounds(std::uint32_t(frame), frameRect, pixelBounds);
					pieces.push_back(Piece{ {}, frame, float(frameRect.W) });
				}
				start = i + 1;
			}

			float width = 0.0f;
			for (const Piece& piece : pieces) {
				width += piece.Width;
			}
			bool alignRight = (align == jjTEXTAPPEARANCE::align_RIGHT);
			UI::Alignment textAlign = UI::Alignment::TopLeft;
			float x;
			if (align == jjTEXTAPPEARANCE::align_CENTER || alignRight) {
				if (pieces.size() == 1 && pieces[0].Frame < 0) {
					// The font aligns each line on its own
					x = xPixel + Offset.X;
					textAlign = (alignRight ? UI::Alignment::TopRight : UI::Alignment::Top);
				} else {
					x = xPixel + Offset.X - (alignRight ? width : std::round(width * 0.5f));
				}
			} else if (xPixel >= 0x4000 && align != jjTEXTAPPEARANCE::align_LEFT) {
				x = GetTextX(xPixel, width);
			} else {
				x = xPixel + Offset.X;
			}
			std::uint16_t z = NextLayer();
			std::int32_t charOffset = 0;
			for (const Piece& piece : pieces) {
				if (piece.Frame < 0) {
					// Added to what's behind, which keeps its hue as in JJ2+ (lavender over purple bricks)
					Target->AdditiveText = IsAdditiveTextMode(spriteMode);
					style.Font->DrawString(Target, piece.Text, charOffset, x, yPixel + Offset.Y + style.OffsetY, z,
						textAlign, color, style.Scale, angleOffset, varianceX, varianceY, speed, style.CharSpacing, style.LineSpacing);
					Target->AdditiveText = false;
				} else {
					// 10 pixels higher than the frame drawn as a sprite, as the characters of JJ2+ (see drawString())
					std::int32_t cell = 0;
					auto* base = tables.ResolveFrame(std::uint32_t(piece.Frame), cell);
					DrawSpriteFrame(Target, z, base, cell, x, yPixel + Offset.Y - 10.0f, 0, 1.0f, 1.0f, 0, spriteMode, param,
						owner->GetSpritePaletteOffset(spriteMode, param));
				}
				x += piece.Width;
			}
		}

		namespace
		{
			// What a character of a string is in the font of an animation: drawn as its frame, a new line or left out - the
			// characters of formatting are left out and `@` breaks the line as in the text of JJ2, unless the appearance shows them
			enum class AnimTextChar { Draw, NewLine, Skip };

			AnimTextChar ClassifyAnimTextChar(std::uint8_t ch, const jjTEXTAPPEARANCE* appearance)
			{
				auto shown = [appearance](jjTEXTAPPEARANCE::ch_ jjTEXTAPPEARANCE::* sign) {
					return (appearance != nullptr && appearance->*sign == jjTEXTAPPEARANCE::ch_DISPLAY);
				};
				switch (ch) {
					case '@': return (shown(&jjTEXTAPPEARANCE::at) ? AnimTextChar::Draw : AnimTextChar::NewLine);
					case '\n': return AnimTextChar::NewLine;
					case '|': return (shown(&jjTEXTAPPEARANCE::pipe) ? AnimTextChar::Draw : AnimTextChar::Skip);
					case '#': return (shown(&jjTEXTAPPEARANCE::hash) ? AnimTextChar::Draw : AnimTextChar::Skip);
					case '~': return (shown(&jjTEXTAPPEARANCE::tilde) ? AnimTextChar::Draw : AnimTextChar::Skip);
					case '^': return (shown(&jjTEXTAPPEARANCE::caret) ? AnimTextChar::Draw : AnimTextChar::Skip);
					case 0xA7: return (shown(&jjTEXTAPPEARANCE::section) ? AnimTextChar::Draw : AnimTextChar::Skip);
					default: return (ch < 32 ? AnimTextChar::Skip : AnimTextChar::Draw);
				}
			}

			// The frame of a character in the font of an animation and its size in the original (a space is an empty frame as wide
			// as the others), `nullptr` for one it has no frame of
			GenericGraphicResource* ResolveAnimTextChar(AnimationTables& tables, const jjANIMATION& animation, std::uint8_t ch,
				std::int32_t& cell, Recti& frameRect)
			{
				if (ch < 32 || ch - 32 >= animation.frameCount) {
					return nullptr;
				}
				std::uint32_t frame = const_cast<jjANIMATION&>(animation).get_firstFrame() + (ch - 32);
				auto* base = tables.ResolveFrame(frame, cell);
				if (base == nullptr || base->FrameCount <= 0) {
					return nullptr;
				}
				Recti pixelBounds;
				if (!tables.GetFrameBounds(frame, frameRect, pixelBounds)) {
					frameRect = base->GetFrameRect(std::clamp<std::int32_t>(cell, 0, base->FrameCount - 1));
				}
				if (ch == ' ') {
					// A space is 7 pixels wide whatever its frame is (measured in JJ2+)
					frameRect.W = 7;
				}
				return base;
			}

			// Much more than fits on the screen, each character of a longer text is a draw of its own
			constexpr std::size_t MaxAnimTextLength = 4096;

			// The width of the line of a string from a character on, each character as wide as its frame and the spacing
			float GetAnimTextLineWidth(AnimationTables& tables, const String& text, std::size_t from, const jjANIMATION& animation,
				const jjTEXTAPPEARANCE* appearance)
			{
				float width = 0.0f;
				std::int32_t spacing = (appearance != nullptr ? appearance->spacing : 0);
				for (std::size_t i = from; i < std::min(text.size(), MaxAnimTextLength); i++) {
					AnimTextChar kind = ClassifyAnimTextChar(std::uint8_t(text[i]), appearance);
					if (kind == AnimTextChar::NewLine) {
						break;
					}
					std::int32_t cell = 0;
					Recti frameRect;
					if (kind == AnimTextChar::Draw && ResolveAnimTextChar(tables, animation, std::uint8_t(text[i]), cell, frameRect) != nullptr) {
						width += float(frameRect.W + spacing);
					}
				}
				return width;
			}
		}

		void jjCANVAS::DrawAnimationText(std::int32_t xPixel, std::int32_t yPixel, const String& text, const jjANIMATION& animation,
			const jjTEXTAPPEARANCE* appearance, std::uint32_t mode, std::uint8_t param) {
			auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			auto& tables = owner->GetAnimationTables();
			std::int32_t paletteOffset = owner->GetSpritePaletteOffset(mode, param);
			std::uint16_t z = NextLayer();
			std::int32_t spacing = (appearance != nullptr ? appearance->spacing : 0);
			auto lineX = [&](std::size_t from) {
				float width = GetAnimTextLineWidth(tables, text, from, animation, appearance);
				switch (appearance != nullptr ? appearance->align : jjTEXTAPPEARANCE::align_DEFAULT) {
					case jjTEXTAPPEARANCE::align_CENTER: return xPixel + Offset.X - std::round(width * 0.5f);
					case jjTEXTAPPEARANCE::align_RIGHT: return xPixel + Offset.X - width;
					case jjTEXTAPPEARANCE::align_LEFT: return xPixel + Offset.X;
					default: return GetTextX(xPixel, xPixel >= 0x4000 ? width : 0.0f);
				}
			};

			// The characters are 10 pixels higher than the frames drawn as sprites at the same position, measured in JJ2+
			constexpr float CharOffsetY = -10.0f;
			float x = lineX(0), y = yPixel + Offset.Y + CharOffsetY;
			float lineHeight = 0.0f;
			for (std::size_t i = 0; i < std::min(text.size(), MaxAnimTextLength); i++) {
				std::uint8_t ch = std::uint8_t(text[i]);
				AnimTextChar kind = ClassifyAnimTextChar(ch, appearance);
				if (kind == AnimTextChar::NewLine) {
					x = lineX(i + 1);
					y += lineHeight;
					continue;
				}
				std::int32_t cell = 0;
				Recti frameRect;
				if (kind == AnimTextChar::Draw) {
					if (auto* base = ResolveAnimTextChar(tables, animation, ch, cell, frameRect)) {
						DrawSpriteFrame(Target, z, base, cell, x, y, 0, 1.0f, 1.0f, 0, mode, param, paletteOffset);
						x += float(frameRect.W + spacing);
						lineHeight = std::max(lineHeight, float(frameRect.H));
					}
				}
			}
		}

		void jjCANVAS::drawString(std::int32_t xPixel, std::int32_t yPixel, const String& text, const jjANIMATION& animation, std::uint32_t mode, std::uint8_t param) {
			// The frames of the animation are the characters from the space on, each as wide as its frame. The mode is STRING::Mode,
			// DARK is drawn translucent, the letters of BOUNCE and SPIN don't move.
			jjTEXTAPPEARANCE appearance{};
			appearance.spacing = 0;
			appearance.align = (mode == 2 ? jjTEXTAPPEARANCE::align_RIGHT : jjTEXTAPPEARANCE::align_DEFAULT);
			std::uint32_t spriteMode;
			switch (mode) {
				case 1: spriteMode = spriteType_TRANSLUCENT; break;
				case 5: spriteMode = spriteType_PALSHIFT; break;
				default: spriteMode = spriteType_NORMAL; break;
			}
			DrawAnimationText(xPixel, yPixel, text, animation, &appearance, spriteMode, param);
		}

		void jjCANVAS::drawStringEx(std::int32_t xPixel, std::int32_t yPixel, const String& text, const jjANIMATION& animation, const jjTEXTAPPEARANCE& appearance, std::uint8_t param1, std::uint32_t spriteMode, std::uint8_t param2) {
			// The spacing, alignment and the characters of formatting the appearance shows (the letters don't move)
			DrawAnimationText(xPixel, yPixel, text, animation, &appearance, spriteMode, param2);
		}

		void jjCANVAS::jjDrawString(float xPixel, float yPixel, const String& text, const jjANIMATION& animation, std::uint32_t mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
			noop();
		}

		void jjCANVAS::jjDrawStringEx(float xPixel, float yPixel, const String& text, const jjANIMATION& animation, const jjTEXTAPPEARANCE& appearance, std::uint8_t param1, std::uint32_t spriteMode, std::uint8_t param2, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
			noop();
		}

		int jjCANVAS::jjGetStringWidth(const String& text, const jjANIMATION& animation, const jjTEXTAPPEARANCE& style) {
			// The widest of the lines, as drawString() lays them out
			auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			auto& tables = owner->GetAnimationTables();
			float width = GetAnimTextLineWidth(tables, text, 0, animation, &style);
			for (std::size_t i = 0; i < std::min(text.size(), MaxAnimTextLength); i++) {
				if (ClassifyAnimTextChar(std::uint8_t(text[i]), &style) == AnimTextChar::NewLine) {
					width = std::max(width, GetAnimTextLineWidth(tables, text, i + 1, animation, &style));
				}
			}
			return std::int32_t(width);
		}
	}

	// TODO

	// What a script draws in the level until the end of the scope is seen only by a player (`playerID`)
	struct LevelScriptLoader::DrawPlayerScope
	{
		LevelScriptLoader* Owner;

		DrawPlayerScope(LevelScriptLoader* owner, std::int8_t playerID)
			: Owner(owner)
		{
			Owner->_drawPlayerID = playerID;
		}

		~DrawPlayerScope()
		{
			Owner->_drawPlayerID = -1;
		}
	};

	// Draws in the level what a script draws by the functions of jjDraw*, see Legacy::ScriptWorldCanvas. The layer the
	// coordinates follow (`layerXY`) isn't taken into account, the coordinates are those of the level.
	static void DrawWorldSprite(LevelScriptLoader* owner, GenericGraphicResource* graphics, std::int32_t cell, float x, float y,
		std::int8_t direction, float scaleX, float scaleY, std::int32_t angle, std::uint32_t mode, std::uint8_t param, std::int8_t layerZ, bool translucent)
	{
		if (graphics == nullptr || ContentResolver::Get().IsHeadless()) {
			return;
		}
		Legacy::ScriptWorldCanvas::SpriteDraw draw = { graphics, cell, x, y, direction, scaleX, scaleY, angle, mode, param, owner->GetLayerDrawZ(layerZ),
			owner->GetSpritePaletteOffset(mode, param) };
		draw.TranslucentFrame = translucent;
		// One right where a player is (a player the script hides and draws itself) follows it between the ticks of the script,
		// as `onPlayerDraw()` does - in JJ2+ both move once per tick, here the player moves in every frame and would leave it behind
		for (Actors::Player* player : owner->GetLevelHandler()->GetPlayers()) {
			// Where the script sees the player, see jjPLAYER::GetTickShift()
			Vector2f pos = player->GetPos();
			if (Legacy::jjPLAYER* store = owner->FindPlayerBackingStore(player)) {
				pos -= store->GetTickShift();
			}
			if (std::abs(x - pos.X) < 0.01f && std::abs(y - (pos.Y + Legacy::jjPLAYER::PlayerOffsetY)) < 0.01f) {
				draw.X = 0.0f;
				draw.Y = Legacy::jjPLAYER::PlayerOffsetY;
				draw.Anchor = player;
				break;
			}
		}
		owner->GetWorldCanvas().AddSprite(draw);
#if defined(TILEMAP_LAYER_EFFECTS)
		if (mode == Legacy::spriteType_CHROMAKEY) {
			// The views copy the scene for it from now on
			if (Tiles::TileMap* tileMap = owner->GetLevelHandler()->TileMap()) {
				tileMap->RequestKeyedSprites();
			}
		}
#endif
	}

	ObjectDraw ObjectDraw::Make(KindType kind, float x, float y, std::uint32_t frame, std::uint32_t mode, std::uint8_t param, std::int8_t layerZ)
	{
		ObjectDraw draw = {};
		draw.Kind = kind;
		draw.X = x;
		draw.Y = y;
		draw.Frame = frame;
		draw.Mode = mode;
		draw.Param = param;
		draw.LayerZ = layerZ;
		draw.ModePalette = true;
		draw.ScaleX = 1.0f;
		draw.ScaleY = 1.0f;
		return draw;
	}

	// Recorded for the clients before anything is drawn, a dedicated server draws nothing (see LevelScriptLoader::BeginObjectDraws())
	static void RecordSpriteDraw(LevelScriptLoader* owner, bool ofSet, float x, float y, std::uint32_t frame, std::uint8_t animation, std::uint8_t frameInAnimation,
		std::int8_t direction, float scaleX, float scaleY, std::int32_t angle, std::uint32_t mode, std::uint8_t param, std::int8_t layerZ)
	{
		if (!owner->IsRecordingObjectDraws()) {
			return;
		}
		ObjectDraw draw = ObjectDraw::Make(ofSet ? ObjectDraw::KindType::Sprite : ObjectDraw::KindType::Frame, x, y, frame, mode, param, layerZ);
		draw.Animation = animation;
		draw.FrameInAnimation = frameInAnimation;
		draw.Direction = direction;
		draw.ScaleX = scaleX;
		draw.ScaleY = scaleY;
		draw.Angle = angle;
		owner->RecordObjectDraw(Death::move(draw));
	}

	static void DrawWorldSolid(LevelScriptLoader* owner, float x, float y, float width, float height, std::uint8_t color,
		std::uint32_t mode, std::uint8_t param, std::int8_t layerZ)
	{
		if (owner->IsRecordingObjectDraws()) {
			ObjectDraw recorded = ObjectDraw::Make(ObjectDraw::KindType::Solid, x, y, color, mode, param, layerZ);
			recorded.ScaleX = width;
			recorded.ScaleY = height;
			owner->RecordObjectDraw(Death::move(recorded));
		}
		if (ContentResolver::Get().IsHeadless()) {
			return;
		}
		Legacy::ScriptWorldCanvas::SolidDraw draw = { x, y, width, height, color, mode, param, owner->GetLayerDrawZ(layerZ) };
		owner->GetWorldCanvas().AddSolid(draw);
	}

	void LevelScriptLoader::jjDrawPixel(float xPixel, float yPixel, std::uint8_t color, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		DrawPlayerScope drawPlayer(owner, playerID);
		DrawWorldSolid(owner, xPixel, yPixel, 1.0f, 1.0f, color, mode, param, layerZ);
	}

	void LevelScriptLoader::jjDrawRectangle(float xPixel, float yPixel, std::int32_t width, std::int32_t height, std::uint8_t color, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		DrawPlayerScope drawPlayer(owner, playerID);
		DrawWorldSolid(owner, xPixel, yPixel, float(width), float(height), color, mode, param, layerZ);
	}

	void LevelScriptLoader::jjDrawSprite(float xPixel, float yPixel, std::int32_t setID, std::uint8_t animation, std::uint8_t frame, std::int8_t direction, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		DrawPlayerScope drawPlayer(owner, playerID);
		RecordSpriteDraw(owner, true, xPixel, yPixel, std::uint32_t(setID), animation, frame, direction, 1.0f, 1.0f, 0, mode, param, layerZ);
		std::int32_t cell = 0;
		bool translucent;
		auto* graphics = owner->GetAnimationTables().ResolveSprite(setID, animation, frame, cell, &translucent);
		DrawWorldSprite(owner, graphics, cell, xPixel, yPixel, direction, 1.0f, 1.0f, 0, mode, param, layerZ, translucent);
	}

	void LevelScriptLoader::jjDrawSpriteFromCurFrame(float xPixel, float yPixel, std::uint32_t sprite, std::int8_t direction, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		DrawPlayerScope drawPlayer(owner, playerID);
		RecordSpriteDraw(owner, false, xPixel, yPixel, sprite, 0, 0, direction, 1.0f, 1.0f, 0, mode, param, layerZ);
		std::int32_t cell = 0;
		bool translucent;
		owner->OnFrameDrawn(xPixel, yPixel, sprite, mode);
		auto* graphics = owner->GetAnimationTables().ResolveFrame(sprite, cell, &translucent);
		DrawWorldSprite(owner, graphics, cell, xPixel, yPixel, direction, 1.0f, 1.0f, 0, mode, param, layerZ, translucent);
	}

	void LevelScriptLoader::jjDrawResizedSprite(float xPixel, float yPixel, std::int32_t setID, std::uint8_t animation, std::uint8_t frame, float xScale, float yScale, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		DrawPlayerScope drawPlayer(owner, playerID);
		RecordSpriteDraw(owner, true, xPixel, yPixel, std::uint32_t(setID), animation, frame, 0, xScale, yScale, 0, mode, param, layerZ);
		std::int32_t cell = 0;
		bool translucent;
		auto* graphics = owner->GetAnimationTables().ResolveSprite(setID, animation, frame, cell, &translucent);
		DrawWorldSprite(owner, graphics, cell, xPixel, yPixel, 0, xScale, yScale, 0, mode, param, layerZ, translucent);
	}

	void LevelScriptLoader::jjDrawResizedSpriteFromCurFrame(float xPixel, float yPixel, std::uint32_t sprite, float xScale, float yScale, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		DrawPlayerScope drawPlayer(owner, playerID);
		RecordSpriteDraw(owner, false, xPixel, yPixel, sprite, 0, 0, 0, xScale, yScale, 0, mode, param, layerZ);
		std::int32_t cell = 0;
		bool translucent;
		owner->OnFrameDrawn(xPixel, yPixel, sprite, mode);
		auto* graphics = owner->GetAnimationTables().ResolveFrame(sprite, cell, &translucent);
		DrawWorldSprite(owner, graphics, cell, xPixel, yPixel, 0, xScale, yScale, 0, mode, param, layerZ, translucent);
	}

	void LevelScriptLoader::jjDrawRotatedSprite(float xPixel, float yPixel, std::int32_t setID, std::uint8_t animation, std::uint8_t frame, std::int32_t angle, float xScale, float yScale, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		DrawPlayerScope drawPlayer(owner, playerID);
		RecordSpriteDraw(owner, true, xPixel, yPixel, std::uint32_t(setID), animation, frame, 0, xScale, yScale, angle, mode, param, layerZ);
		std::int32_t cell = 0;
		bool translucent;
		auto* graphics = owner->GetAnimationTables().ResolveSprite(setID, animation, frame, cell, &translucent);
		DrawWorldSprite(owner, graphics, cell, xPixel, yPixel, 0, xScale, yScale, angle, mode, param, layerZ, translucent);
	}

	void LevelScriptLoader::jjDrawRotatedSpriteFromCurFrame(float xPixel, float yPixel, std::uint32_t sprite, std::int32_t angle, float xScale, float yScale, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		DrawPlayerScope drawPlayer(owner, playerID);
		RecordSpriteDraw(owner, false, xPixel, yPixel, sprite, 0, 0, 0, xScale, yScale, angle, mode, param, layerZ);
		std::int32_t cell = 0;
		bool translucent;
		owner->OnFrameDrawn(xPixel, yPixel, sprite, mode);
		auto* graphics = owner->GetAnimationTables().ResolveFrame(sprite, cell, &translucent);
		DrawWorldSprite(owner, graphics, cell, xPixel, yPixel, 0, xScale, yScale, angle, mode, param, layerZ, translucent);
	}

	Legacy::ScriptWorldCanvas& LevelScriptLoader::GetWorldCanvas()
	{
		if (_worldCanvas == nullptr) {
			_worldCanvas = std::make_unique<Legacy::ScriptWorldCanvas>();
			// In the order the script draws, as in JJ2+ (a bomb drawn behind a pumpkin)
			_worldCanvas->OrderedDraws = true;
			_worldCanvas->EffectsOwner = _levelHandler;
			_worldCanvas->Owner = this;
			_worldCanvas->SetParent(_levelHandler->_rootNode.get());
		}
		_worldCanvas->DrawPlayerID = _drawPlayerID;
		return *_worldCanvas;
	}

	LevelScriptLoader::ObjectDrawList* LevelScriptLoader::BeginObjectDraws(Actors::ActorBase* actor)
	{
		ObjectDrawList* previous = _recordingDraws;
		if (_recordsObjectDraws && actor != nullptr) {
			auto& list = _objectDraws[actor];
			if (list == nullptr) {
				list = std::make_unique<ObjectDrawList>();
			}
			list->Draws.clear();
			_recordingDraws = list.get();
		}
		return previous;
	}

	void LevelScriptLoader::EndObjectDraws(Actors::ActorBase* actor, ObjectDrawList* previous)
	{
		if (!_recordsObjectDraws || actor == nullptr) {
			return;
		}
		if (_recordingDraws != nullptr) {
			// Relative to where the object is, the clients draw them where their copy of it is
			_recordingDraws->Origin = actor->GetPos();
		}
		_recordingDraws = previous;
	}

	void LevelScriptLoader::RestartObjectDraws(const Legacy::WorldDrawCounts& counts)
	{
		if (_recordingDraws != nullptr) {
			_recordingDraws->Draws.clear();
		}
		if (_worldCanvas != nullptr) {
			_worldCanvas->Truncate(counts);
		}
	}

	Legacy::WorldDrawCounts LevelScriptLoader::GetWorldDrawCounts() const
	{
		return (_worldCanvas != nullptr ? _worldCanvas->GetCounts() : Legacy::WorldDrawCounts{});
	}

	void LevelScriptLoader::RecordObjectDraw(ObjectDraw draw)
	{
		// More than a sensible object draws in a tick isn't sent
		constexpr std::size_t MaxDrawsPerObject = 256;
		if (_recordingDraws != nullptr && _recordingDraws->Draws.size() < MaxDrawsPerObject) {
			draw.PlayerID = _drawPlayerID;
			_recordingDraws->Draws.push_back(Death::move(draw));
		}
	}

	void LevelScriptLoader::ForgetObjectDraws(const Actors::ActorBase* actor)
	{
		auto it = _objectDraws.find(actor);
		if (it != _objectDraws.end()) {
			if (_recordingDraws == it->second.get()) {
				_recordingDraws = nullptr;
			}
			_objectDraws.erase(it);
		}
	}

	// Positions are in quarters of a pixel
	static constexpr float ObjectDrawPositionScale = 4.0f;
	static constexpr std::uint32_t MaxObjectDrawTextLength = 256;
	// Written with the kind, the player that sees it follows
	static constexpr std::uint8_t ObjectDrawHasPlayer = 0x80;

	// A frame goes by where it is in its set, the indices of the frame table differ between the machines
	static void WriteDrawnFrame(const Legacy::AnimationTables* tables, std::uint32_t frame, Stream& dest)
	{
		std::uint32_t setID, load, animInSet, frameInAnim;
		if (tables != nullptr && tables->GetFrameLocation(frame, setID, load, animInSet, frameInAnim)) {
			dest.WriteVariableUint32(setID + 1);
			dest.WriteVariableUint32(load);
			dest.WriteVariableUint32(animInSet);
			dest.WriteVariableUint32(frameInAnim);
		} else {
			dest.WriteVariableUint32(0);
			dest.WriteVariableUint32(frame);
		}
	}

	static std::uint32_t ReadDrawnFrame(Legacy::AnimationTables& tables, Stream& src)
	{
		std::uint32_t setPlusOne = src.ReadVariableUint32();
		if (setPlusOne == 0) {
			return src.ReadVariableUint32();
		}
		std::uint32_t load = src.ReadVariableUint32();
		std::uint32_t animInSet = src.ReadVariableUint32();
		std::uint32_t frameInAnim = src.ReadVariableUint32();
		return tables.FindFrameByLocation(setPlusOne - 1, load, animInSet, frameInAnim);
	}

	bool LevelScriptLoader::WriteObjectDraws(const Actors::ActorBase* actor, Stream& dest) const
	{
		auto it = _objectDraws.find(actor);
		if (it == _objectDraws.end()) {
			return false;
		}
		const ObjectDrawList& list = *it->second;
		dest.WriteVariableUint32(std::uint32_t(list.Draws.size()));
		for (const ObjectDraw& draw : list.Draws) {
			dest.WriteValue<std::uint8_t>(std::uint8_t(draw.Kind) | (draw.PlayerID >= 0 ? ObjectDrawHasPlayer : 0));
			if (draw.PlayerID >= 0) {
				dest.WriteValue<std::int8_t>(draw.PlayerID);
			}
			dest.WriteVariableInt32(std::int32_t(std::lround((draw.X - list.Origin.X) * ObjectDrawPositionScale)));
			dest.WriteVariableInt32(std::int32_t(std::lround((draw.Y - list.Origin.Y) * ObjectDrawPositionScale)));
			dest.WriteValue<std::int8_t>(draw.LayerZ);
			switch (draw.Kind) {
				case ObjectDraw::KindType::Frame:
				case ObjectDraw::KindType::Sprite:
					if (draw.Kind == ObjectDraw::KindType::Sprite) {
						dest.WriteVariableUint32(draw.Frame);
						dest.WriteVariableUint32(draw.Animation);
						dest.WriteVariableUint32(draw.FrameInAnimation);
					} else {
						WriteDrawnFrame(_animTables.get(), draw.Frame, dest);
					}
					dest.WriteValue<std::int8_t>(draw.Direction);
					dest.WriteValueAsLE<float>(draw.ScaleX);
					dest.WriteValueAsLE<float>(draw.ScaleY);
					dest.WriteVariableInt32(draw.Angle);
					dest.WriteVariableUint32(draw.Mode);
					dest.WriteValue<std::uint8_t>(draw.Param);
					dest.WriteValue<std::uint8_t>(draw.ModePalette ? 1 : 0);
					break;
				case ObjectDraw::KindType::Vine:
					WriteDrawnFrame(_animTables.get(), draw.Frame, dest);
					dest.WriteVariableInt32(draw.Angle);
					dest.WriteVariableInt32(draw.Curvature);
					dest.WriteVariableUint32(draw.Mode);
					dest.WriteValue<std::uint8_t>(draw.Param);
					break;
				case ObjectDraw::KindType::Solid:
					dest.WriteValue<std::uint8_t>(std::uint8_t(draw.Frame));
					dest.WriteValueAsLE<float>(draw.ScaleX);
					dest.WriteValueAsLE<float>(draw.ScaleY);
					dest.WriteVariableUint32(draw.Mode);
					dest.WriteValue<std::uint8_t>(draw.Param);
					break;
				case ObjectDraw::KindType::Tile:
					dest.WriteVariableUint32(draw.Frame);
					dest.WriteValue<std::uint8_t>(std::uint8_t(draw.Animation));
					break;
				case ObjectDraw::KindType::Text: {
					std::uint32_t length = std::min<std::uint32_t>(std::uint32_t(draw.Text.size()), MaxObjectDrawTextLength);
					dest.WriteVariableUint32(draw.Frame);
					dest.WriteValueAsLE<std::uint32_t>(draw.Mode);
					dest.WriteVariableUint32(length);
					dest.Write(draw.Text.data(), length);
					break;
				}
				case ObjectDraw::KindType::Platform:
					dest.WriteValueAsLE<float>(draw.ScaleX);
					dest.WriteValueAsLE<float>(draw.ScaleY);
					break;
			}
		}
		return true;
	}

	bool LevelScriptLoader::SetRemoteObjectDraws(std::uint32_t actorId, const std::shared_ptr<Actors::ActorBase>& anchor, Stream& src)
	{
		constexpr std::uint32_t MaxDrawsPerObject = 256;

		std::uint32_t count = src.ReadVariableUint32();
		if (count > MaxDrawsPerObject) {
			return false;
		}
		auto [entryIt, added] = _remoteObjectDraws.try_emplace(actorId);
		RemoteObjectDraws& entry = entryIt->second;
		if (added) {
			entry.LastOrigin = Vector2f::Zero;
			entry.WasPlatform = false;
		}
		entry.Anchor = anchor;
		entry.Draws.clear();
		for (std::uint32_t i = 0; i < count; i++) {
			ObjectDraw draw = {};
			std::uint8_t kind = src.ReadValue<std::uint8_t>();
			draw.Kind = ObjectDraw::KindType(kind & ~ObjectDrawHasPlayer);
			draw.PlayerID = ((kind & ObjectDrawHasPlayer) != 0 ? src.ReadValue<std::int8_t>() : std::int8_t(-1));
			draw.X = float(src.ReadVariableInt32()) / ObjectDrawPositionScale;
			draw.Y = float(src.ReadVariableInt32()) / ObjectDrawPositionScale;
			draw.LayerZ = src.ReadValue<std::int8_t>();
			draw.ScaleX = 1.0f;
			draw.ScaleY = 1.0f;
			switch (draw.Kind) {
				case ObjectDraw::KindType::Frame:
				case ObjectDraw::KindType::Sprite:
					if (draw.Kind == ObjectDraw::KindType::Sprite) {
						draw.Frame = src.ReadVariableUint32();
						draw.Animation = std::uint16_t(src.ReadVariableUint32());
						draw.FrameInAnimation = std::uint16_t(src.ReadVariableUint32());
					} else {
						draw.Frame = ReadDrawnFrame(GetAnimationTables(), src);
					}
					draw.Direction = src.ReadValue<std::int8_t>();
					draw.ScaleX = src.ReadValueAsLE<float>();
					draw.ScaleY = src.ReadValueAsLE<float>();
					draw.Angle = src.ReadVariableInt32();
					draw.Mode = src.ReadVariableUint32();
					draw.Param = src.ReadValue<std::uint8_t>();
					draw.ModePalette = (src.ReadValue<std::uint8_t>() != 0);
					break;
				case ObjectDraw::KindType::Vine:
					draw.Frame = ReadDrawnFrame(GetAnimationTables(), src);
					draw.Angle = src.ReadVariableInt32();
					draw.Curvature = src.ReadVariableInt32();
					draw.Mode = src.ReadVariableUint32();
					draw.Param = src.ReadValue<std::uint8_t>();
					break;
				case ObjectDraw::KindType::Solid:
					draw.Frame = src.ReadValue<std::uint8_t>();
					draw.ScaleX = src.ReadValueAsLE<float>();
					draw.ScaleY = src.ReadValueAsLE<float>();
					draw.Mode = src.ReadVariableUint32();
					draw.Param = src.ReadValue<std::uint8_t>();
					break;
				case ObjectDraw::KindType::Tile:
					draw.Frame = src.ReadVariableUint32();
					draw.Animation = src.ReadValue<std::uint8_t>();
					break;
				case ObjectDraw::KindType::Text: {
					draw.Frame = src.ReadVariableUint32();
					draw.Mode = src.ReadValueAsLE<std::uint32_t>();
					std::uint32_t length = src.ReadVariableUint32();
					if (length > MaxObjectDrawTextLength) {
						entry.Draws.clear();
						return added;
					}
					draw.Text = String(NoInit, length);
					if (src.Read(draw.Text.data(), length) != std::int64_t(length)) {
						entry.Draws.clear();
						return added;
					}
					break;
				}
				case ObjectDraw::KindType::Platform:
					draw.ScaleX = src.ReadValueAsLE<float>();
					draw.ScaleY = src.ReadValueAsLE<float>();
					break;
				default:
					// Something this version doesn't know, what follows can't be read
					entry.Draws.clear();
					return added;
			}
			if (!isFinite(draw.ScaleX) || !isFinite(draw.ScaleY)) {
				continue;
			}
			entry.Draws.push_back(Death::move(draw));
		}
		return added;
	}

	void LevelScriptLoader::RemoveRemoteObjectDraws(std::uint32_t actorId)
	{
		_remoteObjectDraws.erase(actorId);
	}

	void LevelScriptLoader::ReplicatePixelExplosion(float x, float y, std::uint32_t frame, std::int32_t direction, std::int32_t style)
	{
		MemoryStream data(28);
		data.WriteValue<std::uint8_t>(std::uint8_t(RemoteEffect::PixelExplosion));
		data.WriteValueAsLE<float>(x);
		data.WriteValueAsLE<float>(y);
		WriteDrawnFrame(_animTables.get(), frame, data);
		data.WriteVariableInt32(direction);
		data.WriteVariableInt32(style);
		SendEffectToClients(Vector2f(x, y), arrayView(data.GetBuffer(), std::size_t(data.GetSize())));
	}

	void LevelScriptLoader::CreateFrameDeathEffect(Vector2f pos, std::uint32_t frame, std::int32_t direction, Actors::ParticleDebrisEffect effect, Vector2f speed,
		std::uint16_t depth)
	{
		if (frame == 0 || effect == Actors::ParticleDebrisEffect::Unknown) {
			return;
		}
		if (IsReplicatingEffects()) {
			MemoryStream data(32);
			data.WriteValue<std::uint8_t>(std::uint8_t(RemoteEffect::DeathEffect));
			data.WriteValueAsLE<float>(pos.X);
			data.WriteValueAsLE<float>(pos.Y);
			WriteDrawnFrame(_animTables.get(), frame, data);
			data.WriteVariableInt32(direction);
			data.WriteValue<std::uint8_t>(std::uint8_t(effect));
			data.WriteValueAsLE<float>(speed.X);
			data.WriteValueAsLE<float>(speed.Y);
			data.WriteValueAsLE<std::uint16_t>(depth);
			SendEffectToClients(pos, arrayView(data.GetBuffer(), std::size_t(data.GetSize())));
		}

		std::int32_t cell = 0;
		auto* graphics = GetAnimationTables().ResolveFrame(frame, cell);
		if (graphics == nullptr) {
			return;
		}
		Actors::DeathEffectSource source;
		source.Base = graphics;
		source.Frame = cell;
		source.PaletteOffset = GetSpritePaletteOffset(Legacy::spriteType_NORMAL, 0);
		source.Pos = pos;
		source.Depth = depth;
		source.FacingLeft = (direction < 0);
		Actors::ActorBase::CreateDeathEffect(_levelHandler, effect, source, speed);
	}

	void LevelScriptLoader::PlayRemoteEffect(Stream& src)
	{
		RemoteEffect kind = RemoteEffect(src.ReadValue<std::uint8_t>());
		float x = src.ReadValueAsLE<float>();
		float y = src.ReadValueAsLE<float>();
		if (!isFinite(x) || !isFinite(y)) {
			return;
		}
		switch (kind) {
			case RemoteEffect::Sample: {
				std::int32_t sampleId = src.ReadVariableInt32();
				std::int32_t volume = src.ReadVariableInt32();
				std::int32_t frequency = src.ReadVariableInt32();
				PlaySample(Vector2f(x, y), sampleId, volume, frequency, false);
				break;
			}
			case RemoteEffect::PrioritySample:
				PlayPrioritySample(src.ReadVariableInt32());
				break;
			case RemoteEffect::PixelExplosion: {
				std::uint32_t frame = ReadDrawnFrame(GetAnimationTables(), src);
				std::int32_t direction = src.ReadVariableInt32();
				std::int32_t style = src.ReadVariableInt32();
				Recti frameRect, bounds;
				if (frame != 0 && GetAnimationTables().GetFrameBounds(frame, frameRect, bounds)) {
					Legacy::jjOBJ::AddPixelExplosion(this, x, y, frame, direction, style);
				}
				break;
			}
			case RemoteEffect::DeathEffect: {
				std::uint32_t frame = ReadDrawnFrame(GetAnimationTables(), src);
				std::int32_t direction = src.ReadVariableInt32();
				std::uint8_t effect = src.ReadValue<std::uint8_t>();
				float speedX = src.ReadValueAsLE<float>();
				float speedY = src.ReadValueAsLE<float>();
				std::uint16_t depth = src.ReadValueAsLE<std::uint16_t>();
				if (effect <= std::uint8_t(Actors::ParticleDebrisEffect::Lightning) && isFinite(speedX) && isFinite(speedY)) {
					CreateFrameDeathEffect(Vector2f(x, y), frame, direction, Actors::ParticleDebrisEffect(effect), Vector2f(speedX, speedY), depth);
				}
				break;
			}
		}
	}

	void LevelScriptLoader::AddRemoteObjectDraws()
	{
		if (_remoteCanvas == nullptr) {
			_remoteCanvas = std::make_unique<Legacy::ScriptWorldCanvas>();
			_remoteCanvas->OrderedDraws = true;
			_remoteCanvas->EffectsOwner = _levelHandler;
			_remoteCanvas->Owner = this;
			_remoteCanvas->SetParent(_levelHandler->_rootNode.get());
		}
		_remoteCanvas->Clear();

		auto& tables = GetAnimationTables();
		SmallVector<std::uint32_t, 4> gone;
		for (auto& [actorId, entry] : _remoteObjectDraws) {
			std::shared_ptr<Actors::ActorBase> anchor = entry.Anchor.lock();
			if (anchor == nullptr || anchor->GetState(Actors::ActorState::IsDestroyed)) {
				if (anchor != nullptr && entry.WasPlatform) {
					for (Actors::Player* player : GetPlayers()) {
						player->CancelCarryingObject(anchor.get());
					}
				}
				gone.push_back(actorId);
				continue;
			}
			Vector2f origin = anchor->GetPos();
			Vector2f delta = (entry.WasPlatform ? origin - entry.LastOrigin : Vector2f::Zero);
			entry.LastOrigin = origin;
			bool isPlatform = false;
			for (const ObjectDraw& draw : entry.Draws) {
				float x = origin.X + draw.X, y = origin.Y + draw.Y;
				std::uint16_t z = GetLayerDrawZ(draw.LayerZ);
				_remoteCanvas->DrawPlayerID = draw.PlayerID;
				switch (draw.Kind) {
					case ObjectDraw::KindType::Platform: {
						// The player of this client stands on it as on the server, as JJ2+ has its machine run bePlatform()
						Legacy::ScriptObjectHost::CarryPlayers(this, anchor.get(), origin.X, AABBf(x, y, x + draw.ScaleX, y + draw.ScaleY), delta);
						isPlatform = true;
						break;
					}
					case ObjectDraw::KindType::Frame:
					case ObjectDraw::KindType::Sprite: {
						std::int32_t cell = 0;
						bool translucent = false;
						auto* graphics = (draw.Kind == ObjectDraw::KindType::Frame
							? tables.ResolveFrame(draw.Frame, cell, &translucent)
							: tables.ResolveSprite(std::int32_t(draw.Frame), std::uint8_t(draw.Animation), std::uint8_t(draw.FrameInAnimation), cell, &translucent));
						if (graphics == nullptr) {
							break;
						}
						Legacy::ScriptWorldCanvas::SpriteDraw sprite = { graphics, cell, x, y, draw.Direction, draw.ScaleX, draw.ScaleY, draw.Angle,
							draw.Mode, draw.Param, z, (draw.ModePalette ? GetSpritePaletteOffset(draw.Mode, draw.Param) : 0) };
						sprite.TranslucentFrame = translucent;
						_remoteCanvas->AddSprite(sprite);
						break;
					}
					case ObjectDraw::KindType::Vine: {
						std::int32_t cell = 0;
						bool translucent = false;
						auto* graphics = tables.ResolveFrame(draw.Frame, cell, &translucent);
						if (graphics == nullptr) {
							break;
						}
						Legacy::ScriptWorldCanvas::SpriteDraw sprite = { graphics, cell, x, y, 0, 1.0f, 1.0f, 0, draw.Mode, draw.Param, z,
							GetVinePaletteOffset(draw.Mode, draw.Param) };
						sprite.TranslucentFrame = translucent;
						sprite.VineLength = draw.Angle;
						sprite.VineCurvature = draw.Curvature;
						_remoteCanvas->AddSprite(sprite);
						break;
					}
					case ObjectDraw::KindType::Solid: {
						Legacy::ScriptWorldCanvas::SolidDraw solid = { x, y, draw.ScaleX, draw.ScaleY, std::uint8_t(draw.Frame), draw.Mode, draw.Param, z };
						_remoteCanvas->AddSolid(solid);
						break;
					}
					case ObjectDraw::KindType::Tile: {
						Legacy::ScriptWorldCanvas::TileDraw tile = { _levelHandler->TileMap(), x, y, std::uint16_t(draw.Frame), std::uint8_t(draw.Animation), z };
						_remoteCanvas->AddTile(tile);
						break;
					}
					case ObjectDraw::KindType::Text: {
						Colorf color(float(draw.Mode & 0xFF) / 255.0f, float((draw.Mode >> 8) & 0xFF) / 255.0f,
							float((draw.Mode >> 16) & 0xFF) / 255.0f, float((draw.Mode >> 24) & 0xFF) / 255.0f);
						_remoteCanvas->AddText({ Compatibility::JJ2Strings::RecodeScriptString(draw.Text), x, y, draw.Frame, color, z });
						break;
					}
				}
			}
			if (entry.WasPlatform && !isPlatform) {
				for (Actors::Player* player : GetPlayers()) {
					player->CancelCarryingObject(anchor.get());
				}
			}
			entry.WasPlatform = isPlatform;
		}
		for (std::uint32_t actorId : gone) {
			_remoteObjectDraws.erase(actorId);
		}
	}

	bool LevelScriptLoader::GetRemoteObjectBounds(const RemoteObjectDraws& entry, Vector2f origin, AABBf& bounds)
	{
		// Only frames drawn at the object itself, not away from it (strings of puppets, gems of a series)
		constexpr float MaxOffset = 16.0f;

		auto& tables = GetAnimationTables();
		bool found = false;
		for (const ObjectDraw& draw : entry.Draws) {
			if ((draw.Kind != ObjectDraw::KindType::Frame && draw.Kind != ObjectDraw::KindType::Sprite) ||
				std::abs(draw.X) > MaxOffset || std::abs(draw.Y) > MaxOffset) {
				continue;
			}
			std::uint32_t frame = draw.Frame;
			if (draw.Kind == ObjectDraw::KindType::Sprite) {
				std::uint32_t frameCount, firstFrame;
				if (!tables.GetAnimationFrames(tables.GetFirstAnim(std::int32_t(draw.Frame)) + draw.Animation, frameCount, firstFrame) || frameCount == 0) {
					continue;
				}
				frame = firstFrame + draw.FrameInAnimation % frameCount;
			}
			Recti frameRect, pixels;
			if (frame == 0 || !tables.GetFrameBounds(frame, frameRect, pixels) || pixels.W <= 0 || pixels.H <= 0) {
				continue;
			}
			float scaleX = std::abs(draw.ScaleX), scaleY = std::abs(draw.ScaleY);
			float left = float(draw.Direction < 0 ? -pixels.X - pixels.W : pixels.X) * scaleX;
			AABBf box(origin.X + draw.X + left, origin.Y + draw.Y + float(pixels.Y) * scaleY,
				origin.X + draw.X + left + float(pixels.W) * scaleX, origin.Y + draw.Y + float(pixels.Y + pixels.H) * scaleY);
			bounds = (found ? AABBf::Combine(bounds, box) : box);
			found = true;
		}
		return found;
	}

	bool LevelScriptLoader::DrawWeaponIcon(UI::Canvas* canvas, Actors::Player* player, WeaponType weapon, Vector2f pos, bool centered, std::uint16_t z,
		std::int32_t shadowZ, float alpha, float scale)
	{
		if (player == nullptr || weapon >= WeaponType::Count) {
			return false;
		}
		std::uint32_t slot = std::uint32_t(weapon) + 1;
		bool powered = ((player->GetWeaponUpgrades()[slot - 1] & 0x01) != 0);
		std::uint32_t firstFrame, frameCount;
		if (!GetWeaponSprite(slot, powered, firstFrame, frameCount) && (!powered || !GetWeaponSprite(slot, false, firstFrame, frameCount))) {
			return false;
		}

		// Placed by the pixels of all the frames together, so the icon doesn't move as it animates
		auto& tables = GetAnimationTables();
		Recti frameRect, pixels, bounds;
		bool found = false;
		for (std::uint32_t i = 0; i < frameCount; i++) {
			if (tables.GetFrameBounds(firstFrame + i, frameRect, pixels) && pixels.W > 0 && pixels.H > 0) {
				if (!found) {
					bounds = pixels;
					found = true;
				} else {
					std::int32_t right = std::max<std::int32_t>(bounds.X + bounds.W, pixels.X + pixels.W);
					std::int32_t bottom = std::max<std::int32_t>(bounds.Y + bounds.H, pixels.Y + pixels.H);
					bounds.X = std::min<std::int32_t>(bounds.X, pixels.X);
					bounds.Y = std::min<std::int32_t>(bounds.Y, pixels.Y);
					bounds.W = right - bounds.X;
					bounds.H = bottom - bounds.Y;
				}
			}
		}
		// Animated as the hook of the weapons animates it, a frame every 4 ticks
		std::uint32_t frame = firstFrame + (std::uint32_t(GetGameTick()) >> 2) % frameCount;
		std::int32_t cell = 0;
		bool translucent = false;
		auto* graphics = tables.ResolveFrame(frame, cell, &translucent);
		if (!found || graphics == nullptr) {
			return false;
		}

		// Only much larger sprites are scaled down, to about the size of the icons of the game
		constexpr float MaxIconSize = 32.0f;
		scale *= std::min<float>(1.0f, MaxIconSize / float(std::max<std::int32_t>(bounds.W, bounds.H)));
		float width = bounds.W * scale, height = bounds.H * scale;
		Vector2f topLeft;
		if (centered) {
			topLeft = Vector2f(roundf(pos.X - width * 0.5f), roundf(pos.Y - height * 0.5f));
		} else {
			// Lower ones are centered on the line of the ammo, as the icons of the game are
			topLeft = Vector2f(roundf(pos.X - width), roundf(pos.Y - height));
			if (height < 20.0f) {
				topLeft.Y -= roundf((20.0f - height) * 0.5f);
			}
		}
		Vector2f hotspot = topLeft - Vector2f(float(bounds.X), float(bounds.Y)) * scale;

		if (shadowZ >= 0) {
			Legacy::DrawSpriteFrame(canvas, std::uint16_t(shadowZ), graphics, cell, hotspot.X, hotspot.Y + 1.6f, 1, scale, scale, 0,
				Legacy::spriteType_SHADOW, 0, 0, translucent, 0, 0, nullptr, alpha * 0.8f);
		}
		Legacy::DrawSpriteFrame(canvas, z, graphics, cell, hotspot.X, hotspot.Y, 1, scale, scale, 0, Legacy::spriteType_NORMAL, 0,
			GetSpritePaletteOffset(Legacy::spriteType_NORMAL, 0), translucent, 0, 0, nullptr, alpha);
		return true;
	}

	std::int32_t LevelScriptLoader::GetSpritePaletteOffset(std::uint32_t mode, std::uint8_t param)
	{
		std::uint16_t kind;
		switch (mode) {
			case Legacy::spriteType_PALSHIFT:
			case Legacy::spriteType_TRANSLUCENTPALSHIFT: kind = 0; break;
			case Legacy::spriteType_SINGLEHUE:
			case Legacy::spriteType_TRANSLUCENTSINGLEHUE: kind = 1; break;
			case Legacy::spriteType_GEM: kind = 2; break;
			case Legacy::spriteType_ALPHAMAP: kind = 3; break;
			case Legacy::spriteType_NEONGLOW: kind = 4; param = std::min<std::uint8_t>(param, 6); break;
			case Legacy::spriteType_PLAYER:
			case Legacy::spriteType_TRANSLUCENTPLAYER: {
				// In the colors of the fur of the player of the parameter
				for (Actors::Player* player : _levelHandler->_players) {
					if (GetScriptPlayerID(player) == param) {
						return std::max<std::int32_t>(player->GetPaletteOffset(), 0);
					}
				}
#if defined(WITH_MULTIPLAYER)
				// Of another machine on a client
				if (auto* remote = runtime_cast<Actors::Multiplayer::RemoteActor>(GetRemotePlayerActor(param))) {
					return std::max<std::int32_t>(remote->GetPaletteOffset(), 0);
				}
#endif
				// A player that isn't in the game, by the fur a script gave it
				if (param < arraySize(_absentPlayers) && _absentPlayers[param] != nullptr) {
					return std::max<std::int32_t>(_absentPlayers[param]->_absentPaletteOffset, 0);
				}
				return 0;
			}
			case Legacy::spriteType_MAPPING:
			case Legacy::spriteType_TRANSLUCENTMAPPING:
				return GetMappingPaletteOffset(param);
			default: return 0;
		}

		std::uint16_t key = std::uint16_t((kind << 8) | param);
		auto it = _spritePaletteOffsets.find(key);
		if (it == _spritePaletteOffsets.end()) {
			auto& resolver = ContentResolver::Get();
			std::int32_t offset;
			switch (kind) {
				case 0: offset = resolver.AcquireShiftedPaletteOffset(param); break;
				case 1: offset = resolver.AcquireSingleHuePaletteOffset(param); break;
				case 2: offset = resolver.AcquireGemPaletteOffset(param); break;
				case 3: offset = resolver.AcquireAlphaMapPaletteOffset(param); break;
				default: offset = resolver.AcquireNeonGlowPaletteOffset(param); break;
			}
			it = _spritePaletteOffsets.emplace(key, offset).first;
		}
		// Without a free row it's drawn in the sprite palette
		return std::max<std::int32_t>(it->second, 0);
	}

	std::int32_t LevelScriptLoader::GetVinePaletteOffset(std::uint32_t mode, std::uint8_t param)
	{
		constexpr std::uint8_t VineBackground = 128;
		std::int32_t offset = GetSpritePaletteOffset(mode, param);
		if (offset != 0) {
			return offset;
		}
		std::uint32_t key = 0x20000u | VineBackground;
		auto it = _spritePaletteOffsets.find(key);
		if (it == _spritePaletteOffsets.end()) {
			it = _spritePaletteOffsets.emplace(key, ContentResolver::Get().AcquireColorKeyPaletteOffset(VineBackground)).first;
		}
		return std::max<std::int32_t>(it->second, 0);
	}

	Texture* LevelScriptLoader::GetDissolveNoise(std::uint8_t color, std::uint8_t density, std::int32_t& paletteOffset)
	{
		constexpr std::int32_t NoiseSize = 64;
		if (ContentResolver::Get().IsHeadless()) {
			return nullptr;
		}
		std::uint32_t key = 0x10000u | (std::uint32_t(color) << 8) | density;
		auto it = _spritePaletteOffsets.find(key);
		if (it == _spritePaletteOffsets.end()) {
			it = _spritePaletteOffsets.emplace(key, ContentResolver::Get().AcquireDissolvePaletteOffset(color, density)).first;
		}
		paletteOffset = it->second;
		if (paletteOffset < 0) {
			return nullptr;
		}
		if (_noiseTexture == nullptr) {
			std::uint8_t pixels[NoiseSize * NoiseSize];
			auto& random = Random();
			for (std::uint8_t& pixel : pixels) {
				pixel = std::uint8_t(random.Next() & 0xFF);
			}
			_noiseTexture = std::make_unique<Texture>("ScriptNoise", Texture::Format::R8, NoiseSize, NoiseSize);
			_noiseTexture->SetMinFiltering(SamplerFilter::Nearest);
			_noiseTexture->SetMagFiltering(SamplerFilter::Nearest);
			_noiseTexture->SetWrap(SamplerWrapping::Repeat);
			_noiseTexture->LoadFromTexels(pixels, 0, 0, NoiseSize, NoiseSize);
		}
		return _noiseTexture.get();
	}

	void LevelScriptLoader::DrawPlayerIcon(UI::Canvas* canvas, std::uint32_t playerIndex, bool isLocal, float x, float y, std::uint16_t z)
	{
		const jjPLAYER* p = nullptr;
		if (isLocal && !_levelHandler->_players.empty()) {
			p = FindPlayerBackingStore(_levelHandler->_players[0]);
		} else if (auto it = _remotePlayerBackingStore.find(std::uint8_t(playerIndex)); it != _remotePlayerBackingStore.end()) {
			p = it->second.get();
		} else if (auto it2 = _playerBackingStore.find(std::uint8_t(playerIndex)); it2 != _playerBackingStore.end()) {
			p = it2->second.get();
		}
		if (p == nullptr || p->_iconFrame < 0) {
			return;
		}
		std::int32_t cell = 0;
		bool translucent;
		auto* base = GetAnimationTables().ResolveFrame(std::uint32_t(p->_iconFrame), cell, &translucent);
		Legacy::DrawSpriteFrame(canvas, z, base, cell, x, y, 1, 1.0f, 1.0f, 0, Legacy::spriteType_PALSHIFT, p->_iconParam,
			GetSpritePaletteOffset(Legacy::spriteType_PALSHIFT, p->_iconParam), translucent);
	}

	std::uint16_t LevelScriptLoader::GetLayerDrawZ(std::int32_t layerNumber) const
	{
		// Every object drawn asks for it, the order of the layers is sorted only once a frame
		const std::uint32_t frame = theApplication().GetFrameCount();
		if (_layerDrawZFrame != frame) {
			_layerDrawZFrame = frame;
			std::memset(_layerDrawZCache, 0, sizeof(_layerDrawZCache));
		}
		std::uint16_t& cached = _layerDrawZCache[std::uint8_t(std::clamp<std::int32_t>(layerNumber, -128, 127) + 128)];
		if (cached == 0) {
			cached = ResolveLayerDrawZ(layerNumber);
		}
		return cached;
	}

	std::uint16_t LevelScriptLoader::ResolveLayerDrawZ(std::int32_t layerNumber) const
	{
		// The sprite layer is where the objects are, on the others just behind the next layer, in front of what the hook of
		// the layer draws (see OnDrawLayers()), as JJ2+ draws the sprites of a layer over it
		Tiles::TileMap* tileMap = _levelHandler->_tileMap.get();
		std::int32_t index;
		if (!_layersOutOfOrder.empty()) {
			// With an order of the layers of a script, the layer is as far from the sprite layer in it as the number is from
			// 4, as measured in JJ2+ (shadows drawn 7 and 8 layers behind it, cars
			// in the sprite layer, behind the layer 3 in front of it)
			SmallVector<std::int32_t, 16> order;
			GetLayerOrder(order);
			std::int32_t spritePos = -1;
			for (std::int32_t i = 0; i < std::int32_t(order.size()); i++) {
				if (tileMap != nullptr && order[i] == tileMap->_sprLayerIndex) {
					spritePos = i;
					break;
				}
			}
			if (spritePos < 0 || order.empty()) {
				index = -1;
			} else {
				std::int32_t pos = std::clamp<std::int32_t>(spritePos + (layerNumber - 4), 0, std::int32_t(order.size()) - 1);
				index = (pos != spritePos ? order[pos] : -1);
			}
		} else {
			index = (layerNumber != 4 ? GetLayerIndex(layerNumber) : -1);
		}
		if (tileMap == nullptr || index < 0 || index >= std::int32_t(tileMap->_layers.size())) {
			return std::uint16_t(ILevelHandler::SpritePlaneZ);
		}
		std::int32_t first = tileMap->_layers[index].Description.Depth + 1;
		std::int32_t last = first + 8;
		for (const auto& other : tileMap->_layers) {
			if (other.Description.Depth >= first && other.Description.Depth <= last) {
				last = std::max<std::int32_t>(other.Description.Depth - 1, first);
			}
		}
		return std::uint16_t(last);
	}

	void LevelScriptLoader::jjDrawSwingingVineSpriteFromCurFrame(float xPixel, float yPixel, std::uint32_t sprite, std::int32_t length, std::int32_t curvature, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		DrawPlayerScope drawPlayer(owner, playerID);
		if (length > 0 && owner->IsRecordingObjectDraws()) {
			ObjectDraw recorded = ObjectDraw::Make(ObjectDraw::KindType::Vine, xPixel, yPixel, sprite, mode, param, layerZ);
			recorded.Angle = length;
			recorded.Curvature = curvature;
			owner->RecordObjectDraw(Death::move(recorded));
		}
		if (length <= 0 || ContentResolver::Get().IsHeadless()) {
			return;
		}
		std::int32_t cell = 0;
		bool translucent;
		auto* graphics = owner->GetAnimationTables().ResolveFrame(sprite, cell, &translucent);
		if (graphics == nullptr) {
			return;
		}
		Legacy::ScriptWorldCanvas::SpriteDraw draw = { graphics, cell, xPixel, yPixel, 0, 1.0f, 1.0f, 0, std::uint32_t(mode), param,
			owner->GetLayerDrawZ(layerZ), owner->GetVinePaletteOffset(mode, param) };
		draw.TranslucentFrame = translucent;
		draw.VineLength = length;
		draw.VineCurvature = curvature;
		owner->GetWorldCanvas().AddSprite(draw);
	}

	void LevelScriptLoader::jjDrawTile(float xPixel, float yPixel, std::uint16_t tile, std::uint32_t tileQuadrant, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		DrawPlayerScope drawPlayer(owner, playerID);
		if (owner->IsRecordingObjectDraws()) {
			ObjectDraw recorded = ObjectDraw::Make(ObjectDraw::KindType::Tile, xPixel, yPixel, tile, 0, 0, layerZ);
			recorded.Animation = std::uint16_t(std::min<std::uint32_t>(tileQuadrant, 4));
			owner->RecordObjectDraw(Death::move(recorded));
		}
		if (ContentResolver::Get().IsHeadless()) {
			return;
		}
		Legacy::ScriptWorldCanvas::TileDraw draw = { owner->_levelHandler->TileMap(), xPixel, yPixel, tile,
			std::uint8_t(std::min<std::uint32_t>(tileQuadrant, 4)), owner->GetLayerDrawZ(layerZ) };
		owner->GetWorldCanvas().AddTile(draw);
	}

	void LevelScriptLoader::jjDrawString(float xPixel, float yPixel, const String& text, std::uint32_t size, std::uint32_t mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
		// STRING::Mode, PALSHIFT shifts the colors of the font by the parameter (as on the HUD, see jjCANVAS::DrawTextBasicSize())
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		DrawPlayerScope drawPlayer(owner, playerID);
		owner->AddWorldText(xPixel, yPixel, text, size, Legacy::GetTextColor(mode == 5 ? std::uint32_t(spriteType_PALSHIFT) : std::uint32_t(spriteType_NORMAL), param), layerZ);
	}

	void LevelScriptLoader::jjDrawStringEx(float xPixel, float yPixel, const String& text, std::uint32_t size, const jjTEXTAPPEARANCE& appearance, std::uint8_t param1, spriteType spriteMode, std::uint8_t param2, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID) {
		// How the letters move isn't drawn in the level
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		DrawPlayerScope drawPlayer(owner, playerID);
		owner->AddWorldText(xPixel, yPixel, text, size, Legacy::GetTextColor(std::uint32_t(spriteMode), param2), layerZ);
	}

	void LevelScriptLoader::AddWorldText(float xPixel, float yPixel, StringView text, std::uint32_t size, const Colorf& color, std::int8_t layerZ)
	{
		if (!text.empty() && IsRecordingObjectDraws()) {
			auto toByte = [](float value) {
				return std::uint32_t(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
			};
			ObjectDraw recorded = ObjectDraw::Make(ObjectDraw::KindType::Text, xPixel, yPixel, size,
				toByte(color.R) | (toByte(color.G) << 8) | (toByte(color.B) << 16) | (toByte(color.A) << 24), 0, layerZ);
			recorded.Text = text;
			RecordObjectDraw(Death::move(recorded));
		}
		if (ContentResolver::Get().IsHeadless() || text.empty()) {
			return;
		}
		GetWorldCanvas().AddText({ Compatibility::JJ2Strings::RecodeScriptString(text), xPixel, yPixel, size, color, GetLayerDrawZ(layerZ) });
	}

	std::int32_t LevelScriptLoader::jjGetStringWidth(const String& text, std::uint32_t size, const jjTEXTAPPEARANCE& style) {
		// The fonts live in ContentResolver (the HUD just borrows them), so this works even when called during script
		// initialization / onLevelLoad, before the HUD has been created
		ScriptTextStyle textStyle = GetScriptTextStyle(size);
		if (textStyle.Font == nullptr) {
			return 0;
		}
		auto recodedText = Compatibility::JJ2Strings::RecodeScriptString(text, false, style.newline == jjTEXTAPPEARANCE::ch_SPECIAL);
		float charSpacing = GetAppearanceCharSpacing(textStyle, recodedText, style.spacing);
		return (std::int32_t)textStyle.Font->MeasureString(recodedText, textStyle.Scale, charSpacing, textStyle.LineSpacing).X;
	}

	void LevelScriptLoader::RegisterLegacyCanvas(asIScriptEngine* engine)
	{
		engine->RegisterObjectType("jjTEXTAPPEARANCE", sizeof(jjTEXTAPPEARANCE), asOBJ_VALUE | asOBJ_POD);
		engine->RegisterObjectBehaviour("jjTEXTAPPEARANCE", asBEHAVE_CONSTRUCT, "void f()", asFUNCTION(jjTEXTAPPEARANCE::constructor), asCALL_CDECL_OBJLAST);
		engine->RegisterObjectBehaviour("jjTEXTAPPEARANCE", asBEHAVE_CONSTRUCT, "void f(STRING::Mode mode)", asFUNCTION(jjTEXTAPPEARANCE::constructorMode), asCALL_CDECL_OBJLAST);
		engine->RegisterObjectMethod("jjTEXTAPPEARANCE", "jjTEXTAPPEARANCE& opAssign(STRING::Mode)", asMETHODPR(jjTEXTAPPEARANCE, operator=, (uint32_t), jjTEXTAPPEARANCE&), asCALL_THISCALL);
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "int xAmp", asOFFSET(jjTEXTAPPEARANCE, xAmp));
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "int yAmp", asOFFSET(jjTEXTAPPEARANCE, yAmp));
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "int spacing", asOFFSET(jjTEXTAPPEARANCE, spacing));
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "bool monospace", asOFFSET(jjTEXTAPPEARANCE, monospace));
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "bool skipInitialHash", asOFFSET(jjTEXTAPPEARANCE, skipInitialHash));
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "bool emoji", asOFFSET(jjTEXTAPPEARANCE, emoji));
		engine->SetDefaultNamespace("STRING");
		/** @brief How a special character of text is treated, see @ref jjTEXTAPPEARANCE */
		engine->RegisterEnum("SignTreatment");
		engine->RegisterEnumValue("SignTreatment", "HIDESIGN", jjTEXTAPPEARANCE::ch_HIDE);	///< The character is left out
		engine->RegisterEnumValue("SignTreatment", "DISPLAYSIGN", jjTEXTAPPEARANCE::ch_DISPLAY);	///< The character is drawn like any other
		engine->RegisterEnumValue("SignTreatment", "SPECIALSIGN", jjTEXTAPPEARANCE::ch_SPECIAL);	///< The character has its special meaning
		/** @brief Horizontal alignment of text, see @ref jjTEXTAPPEARANCE::align */
		engine->RegisterEnum("Alignment");
		engine->RegisterEnumValue("Alignment", "DEFAULT", jjTEXTAPPEARANCE::align_DEFAULT);	///< Alignment selected by the x coordinate
		engine->RegisterEnumValue("Alignment", "LEFT", jjTEXTAPPEARANCE::align_LEFT);	///< Text starts at the x coordinate
		engine->RegisterEnumValue("Alignment", "CENTER", jjTEXTAPPEARANCE::align_CENTER);	///< Text is centered on the x coordinate
		engine->RegisterEnumValue("Alignment", "RIGHT", jjTEXTAPPEARANCE::align_RIGHT);	///< Text ends at the x coordinate
		engine->SetDefaultNamespace("");
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "STRING::SignTreatment at", asOFFSET(jjTEXTAPPEARANCE, at));
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "STRING::SignTreatment caret", asOFFSET(jjTEXTAPPEARANCE, caret));
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "STRING::SignTreatment hash", asOFFSET(jjTEXTAPPEARANCE, hash));
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "STRING::SignTreatment newline", asOFFSET(jjTEXTAPPEARANCE, newline));
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "STRING::SignTreatment pipe", asOFFSET(jjTEXTAPPEARANCE, pipe));
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "STRING::SignTreatment section", asOFFSET(jjTEXTAPPEARANCE, section));
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "STRING::SignTreatment tilde", asOFFSET(jjTEXTAPPEARANCE, tilde));
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "STRING::SignTreatment backslashColor", asOFFSET(jjTEXTAPPEARANCE, backslashColor));
		engine->RegisterObjectProperty("jjTEXTAPPEARANCE", "STRING::Alignment align", asOFFSET(jjTEXTAPPEARANCE, align));

		engine->RegisterObjectType("jjCANVAS", sizeof(jjCANVAS), asOBJ_REF | asOBJ_NOCOUNT);
		engine->RegisterObjectMethod("jjCANVAS", "void drawPixel(int xPixel, int yPixel, uint8 color, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0)", asMETHOD(jjCANVAS, DrawPixel), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjCANVAS", "void drawRectangle(int xPixel, int yPixel, int width, int height, uint8 color, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0)", asMETHOD(jjCANVAS, DrawRectangle), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjCANVAS", "void drawSprite(int xPixel, int yPixel, int setID, uint8 animation, uint8 frame, int8 direction = 0, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0)", asMETHOD(jjCANVAS, DrawSprite), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjCANVAS", "void drawSpriteFromCurFrame(int xPixel, int yPixel, uint sprite, int8 direction = 0, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0)", asMETHOD(jjCANVAS, DrawCurFrameSprite), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjCANVAS", "void drawResizedSprite(int xPixel, int yPixel, int setID, uint8 animation, uint8 frame, float xScale, float yScale, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0)", asMETHOD(jjCANVAS, DrawResizedSprite), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjCANVAS", "void drawResizedSpriteFromCurFrame(int xPixel, int yPixel, uint sprite, float xScale, float yScale, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0)", asMETHOD(jjCANVAS, DrawResizedCurFrameSprite), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjCANVAS", "void drawRotatedSprite(int xPixel, int yPixel, int setID, uint8 animation, uint8 frame, int angle, float xScale = 1, float yScale = 1, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0)", asMETHOD(jjCANVAS, DrawTransformedSprite), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjCANVAS", "void drawRotatedSpriteFromCurFrame(int xPixel, int yPixel, uint sprite, int angle, float xScale = 1, float yScale = 1, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0)", asMETHOD(jjCANVAS, DrawTransformedCurFrameSprite), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjCANVAS", "void drawSwingingVineSpriteFromCurFrame(int xPixel, int yPixel, uint sprite, int length, int curvature, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0)", asMETHOD(jjCANVAS, DrawSwingingVine), asCALL_THISCALL);

		engine->RegisterObjectMethod("jjCANVAS", "void drawTile(int xPixel, int yPixel, uint16 tile, TILE::Quadrant tileQuadrant = TILE::ALLQUADRANTS)", asMETHOD(jjCANVAS, ExternalDrawTile), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjCANVAS", "void drawString(int xPixel, int yPixel, const ::string &in text, STRING::Size size = STRING::SMALL, STRING::Mode mode = STRING::NORMAL, uint8 param = 0)", asMETHOD(jjCANVAS, DrawTextBasicSize), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjCANVAS", "void drawString(int xPixel, int yPixel, const ::string &in text, STRING::Size size, const jjTEXTAPPEARANCE &in appearance, uint8 param1 = 0, SPRITE::Mode spriteMode = SPRITE::PALSHIFT, uint8 param2 = 0)", asMETHOD(jjCANVAS, DrawTextExtSize), asCALL_THISCALL);

		/**
		 * @brief Draws a single pixel into the level
		 *
		 * Unlike the @ref jjCANVAS methods, the `jjDraw*` functions only queue the drawing; it happens later in the
		 * frame, in the order of the calls. Coordinates are in level pixels. `layerZ` selects the layer the graphic
		 * appears in front of, 4 being the sprite layer; if the layer order was changed, its distance from 4 counts
		 * from the sprite layer. With `playerID`, only that player sees it.
		 * @partialsupport `layerXY` is currently ignored: the graphic always uses level coordinates.
		 */
		engine->RegisterGlobalFunction("void jjDrawPixel(float xPixel, float yPixel, uint8 color, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0, int8 layerZ = 4, uint8 layerXY = 4, int8 playerID = -1)", asFUNCTION(jjDrawPixel), asCALL_CDECL);
		/**
		 * @brief Draws a filled rectangle into the level
		 *
		 * The level counterpart of @ref jjCANVAS::drawRectangle(); see @ref jjDrawPixel() for the layer and player
		 * parameters.
		 * @partialsupport `layerXY` is ignored, as in @ref jjDrawPixel().
		 */
		engine->RegisterGlobalFunction("void jjDrawRectangle(float xPixel, float yPixel, int width, int height, uint8 color, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0, int8 layerZ = 4, uint8 layerXY = 4, int8 playerID = -1)", asFUNCTION(jjDrawRectangle), asCALL_CDECL);
		/**
		 * @brief Draws a frame of an animation set into the level
		 *
		 * The level counterpart of @ref jjCANVAS::drawSprite(); see @ref jjDrawPixel() for the layer and player parameters.
		 * @partialsupport `layerXY` is ignored, as in @ref jjDrawPixel().
		 */
		engine->RegisterGlobalFunction("void jjDrawSprite(float xPixel, float yPixel, int setID, uint8 animation, uint8 frame, int8 direction = 0, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0, int8 layerZ = 4, uint8 layerXY = 4, int8 playerID = -1)", asFUNCTION(jjDrawSprite), asCALL_CDECL);
		/**
		 * @brief Draws a frame given by its index in @ref jjAnimFrames into the level
		 *
		 * The level counterpart of @ref jjCANVAS::drawSpriteFromCurFrame(); see @ref jjDrawPixel() for the layer and player
		 * parameters.
		 * @partialsupport `layerXY` is ignored, as in @ref jjDrawPixel().
		 */
		engine->RegisterGlobalFunction("void jjDrawSpriteFromCurFrame(float xPixel, float yPixel, uint sprite, int8 direction = 0, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0, int8 layerZ = 4, uint8 layerXY = 4, int8 playerID = -1)", asFUNCTION(jjDrawSpriteFromCurFrame), asCALL_CDECL);
		/**
		 * @brief Draws a scaled frame of an animation set into the level
		 *
		 * The level counterpart of @ref jjCANVAS::drawResizedSprite(); see @ref jjDrawPixel() for the layer and player
		 * parameters.
		 * @partialsupport `layerXY` is ignored, as in @ref jjDrawPixel().
		 */
		engine->RegisterGlobalFunction("void jjDrawResizedSprite(float xPixel, float yPixel, int setID, uint8 animation, uint8 frame, float xScale, float yScale, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0, int8 layerZ = 4, uint8 layerXY = 4, int8 playerID = -1)", asFUNCTION(jjDrawResizedSprite), asCALL_CDECL);
		/**
		 * @brief Draws a scaled frame given by its index in @ref jjAnimFrames into the level
		 *
		 * The level counterpart of @ref jjCANVAS::drawResizedSpriteFromCurFrame(); see @ref jjDrawPixel() for the layer and
		 * player parameters.
		 * @partialsupport `layerXY` is ignored, as in @ref jjDrawPixel().
		 */
		engine->RegisterGlobalFunction("void jjDrawResizedSpriteFromCurFrame(float xPixel, float yPixel, uint sprite, float xScale, float yScale, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0, int8 layerZ = 4, uint8 layerXY = 4, int8 playerID = -1)", asFUNCTION(jjDrawResizedSpriteFromCurFrame), asCALL_CDECL);
		/**
		 * @brief Draws a rotated and scaled frame of an animation set into the level
		 *
		 * The level counterpart of @ref jjCANVAS::drawRotatedSprite(); see @ref jjDrawPixel() for the layer and player
		 * parameters.
		 * @partialsupport `layerXY` is ignored, as in @ref jjDrawPixel().
		 */
		engine->RegisterGlobalFunction("void jjDrawRotatedSprite(float xPixel, float yPixel, int setID, uint8 animation, uint8 frame, int angle, float xScale = 1, float yScale = 1, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0, int8 layerZ = 4, uint8 layerXY = 4, int8 playerID = -1)", asFUNCTION(jjDrawRotatedSprite), asCALL_CDECL);
		/**
		 * @brief Draws a rotated and scaled frame given by its index in @ref jjAnimFrames into the level
		 *
		 * The level counterpart of @ref jjCANVAS::drawRotatedSpriteFromCurFrame(); see @ref jjDrawPixel() for the layer and
		 * player parameters.
		 * @partialsupport `layerXY` is ignored, as in @ref jjDrawPixel().
		 */
		engine->RegisterGlobalFunction("void jjDrawRotatedSpriteFromCurFrame(float xPixel, float yPixel, uint sprite, int angle, float xScale = 1, float yScale = 1, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0, int8 layerZ = 4, uint8 layerXY = 4, int8 playerID = -1)", asFUNCTION(jjDrawRotatedSpriteFromCurFrame), asCALL_CDECL);

		/**
		 * @brief Draws a frame bent like a swinging vine into the level
		 *
		 * The level counterpart of @ref jjCANVAS::drawSwingingVineSpriteFromCurFrame(); see @ref jjDrawPixel() for the layer
		 * and player parameters.
		 * @partialsupport `layerXY` is ignored, as in @ref jjDrawPixel().
		 */
		engine->RegisterGlobalFunction("void jjDrawSwingingVineSpriteFromCurFrame(float xPixel, float yPixel, uint sprite, int length, int curvature, SPRITE::Mode mode = SPRITE::NORMAL, uint8 param = 0, int8 layerZ = 4, uint8 layerXY = 4, int8 playerID = -1)", asFUNCTION(jjDrawSwingingVineSpriteFromCurFrame), asCALL_CDECL);
		/**
		 * @brief Draws a tile of the tile set into the level
		 *
		 * The level counterpart of @ref jjCANVAS::drawTile(); see @ref jjDrawPixel() for the layer and player parameters.
		 * The tile is only drawn, it doesn't become solid.
		 * @partialsupport `layerXY` is ignored, as in @ref jjDrawPixel().
		 */
		engine->RegisterGlobalFunction("void jjDrawTile(float xPixel, float yPixel, uint16 tile, TILE::Quadrant tileQuadrant = TILE::ALLQUADRANTS, int8 layerZ = 4, uint8 layerXY = 4, int8 playerID = -1)", asFUNCTION(jjDrawTile), asCALL_CDECL);
		/**
		 * @brief Draws text in one of the built-in font sizes into the level
		 *
		 * The level counterpart of @ref jjCANVAS::drawString(); see @ref jjDrawPixel() for the layer and player
		 * parameters.
		 * @partialsupport The string modes have no effect here, the text is drawn plain. `layerXY` is ignored, and
		 * frames of the font a script replaced and `^` as ∞ aren't drawn.
		 */
		engine->RegisterGlobalFunction("void jjDrawString(float xPixel, float yPixel, const ::string &in text, STRING::Size size = STRING::SMALL, STRING::Mode mode = STRING::NORMAL, uint8 param = 0, int8 layerZ = 4, uint8 layerXY = 4, int8 playerID = -1)", asFUNCTION(jjDrawString), asCALL_CDECL);
		/**
		 * @brief Draws text in one of the built-in font sizes into the level, with a custom appearance
		 *
		 * See @ref jjDrawPixel() for the layer and player parameters.
		 * @partialsupport Only `spriteMode` and `param2` are used to color the text, with the subset of modes
		 * @ref jjCANVAS::drawString() supports (`BLEND_LUMINANCE` isn't added to what's behind); the appearance, `param1`
		 * and `layerXY` have no effect here.
		 */
		engine->RegisterGlobalFunction("void jjDrawString(float xPixel, float yPixel, const ::string &in text, STRING::Size size, const jjTEXTAPPEARANCE &in appearance, uint8 param1 = 0, SPRITE::Mode spriteMode = SPRITE::PALSHIFT, uint8 param2 = 0, int8 layerZ = 4, uint8 layerXY = 4, int8 playerID = -1)", asFUNCTION(jjDrawStringEx), asCALL_CDECL);
		/**
		 * @brief Returns the width of text in one of the built-in font sizes
		 *
		 * Measured in pixels, taking `spacing` and the treatment of line feeds from the appearance into account; for
		 * text of several lines, the width of the widest one. Works before the HUD exists, e.g. in @ref onLevelLoad().
		 */
		engine->RegisterGlobalFunction("int jjGetStringWidth(const ::string &in text, STRING::Size size, const jjTEXTAPPEARANCE &in style)", asFUNCTION(jjGetStringWidth), asCALL_CDECL);
	}
}

#endif
