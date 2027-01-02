#include "DynamicSplitscreen.h"

#if defined(WITH_DYNAMIC_SPLITSCREEN)

#include "PlayerViewport.h"
#include "../LevelHandler.h"
#include "../PreferencesCache.h"
#include "../Actors/Player.h"
#include "../UI/HUD.h"

#include "../../nCine/tracy.h"
#include "../../nCine/Base/Algorithms.h"
#include "../../nCine/Graphics/RenderQueue.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace Jazz2::Rendering
{
	DynamicSplitscreen::CellMesh::CellMesh()
		: Vertices{}, Command(RenderCommand::Type::MeshSprite)
	{
	}

	DynamicSplitscreen::DynamicSplitscreen(LevelHandler* levelHandler)
		: _levelHandler(levelHandler), _views{}, _dividers(256), _menuDividers(256), _maxSharedZoom(1.0f), _maxSplitZoom(1.0f),
			_isPrepared(false)
	{
		SetVisitOrderState(SceneNode::VisitOrderState::Disabled);
	}

	float DynamicSplitscreen::GetMaxZoom(Vector2i sceneBound, Vector2i maxViewSize, std::int32_t viewCount)
	{
		if (!PreferencesCache::PreferZoomOut) {
			return 1.0f;
		}
		float maxWidth = (viewCount >= 3 ? MaxSplitViewWidth : MaxSharedViewWidth);
		if (maxViewSize.X > 0 && maxViewSize.Y > 0) {
			maxWidth = std::min(maxWidth, (float)maxViewSize.X);
		}
		return std::max(maxWidth / std::max<std::int32_t>(sceneBound.X, 1), 1.0f);
	}

	Vector2i DynamicSplitscreen::GetRenderedViewSize(Vector2i viewSize, float maxZoom)
	{
		// The same number of pixels is added on both sides, so they stay aligned without zoom
		const float margin = std::max(maxZoom - 1.0f, 0.0f) * 0.5f;
		return Vector2i(viewSize.X + 2 * (std::int32_t)std::ceil(viewSize.X * margin), viewSize.Y + 2 * (std::int32_t)std::ceil(viewSize.Y * margin));
	}

	void DynamicSplitscreen::Initialize(SceneNode* outputNode)
	{
		SetParent(outputNode);

		_maxSharedZoom = GetMaxZoom(_levelHandler->_sceneBound, _levelHandler->_maxViewSize, 2);
		_maxSplitZoom = _levelHandler->GetMaxDynamicZoom(_levelHandler->_sceneBound);

		// Textures of all views were created again
		for (View& view : _views) {
			view = {};
		}
		_isPrepared = false;
		Update(0.0f);
	}

	bool DynamicSplitscreen::Update(float timeMult)
	{
		ZoneScopedC(0x4876AF);

		SplitscreenLayout::ViewInput inputs[MaxViews] = {};
		PlayerViewport* viewports[MaxViews] = {};
		std::int32_t count = 0;
		for (auto& viewport : _levelHandler->_assignedViewports) {
			auto* player = runtime_cast<Actors::Player>(viewport->GetTargetActor());
			if (player == nullptr || player->GetPlayerIndex() >= MaxViews || !viewport->_isInCell) {
				continue;
			}
			const std::int32_t index = player->GetPlayerIndex();
			SplitscreenLayout::ViewInput& input = inputs[index];
			input.IsPresent = true;
			input.IsWaiting = _levelHandler->IsPlayerWaiting(player);
			input.Focus = viewport->_cameraFocusPos;
			input.Bounds = viewport->_viewBounds;
			if (player->GetPlayerType() == PlayerType::Spectate) {
				input.ShareKey = 0x80000000u | (std::uint32_t)index;
			} else if (viewport->_cameraFixedX || viewport->_cameraFixedY) {
				// Shared only if it's fixed at the same place
				const std::uint32_t x = (viewport->_cameraFixedX ? (std::uint32_t)(std::int32_t)viewport->_cameraFixedPos.X & 0x7FFF : 0x7FFF);
				const std::uint32_t y = (viewport->_cameraFixedY ? (std::uint32_t)(std::int32_t)viewport->_cameraFixedPos.Y & 0x7FFF : 0x7FFF);
				input.ShareKey = 0x40000000u | (x << 15) | y;
			}
			if (_levelHandler->_hud != nullptr) {
				_levelHandler->_hud->GetElementSizes(player, arrayView(input.HudSizes));
			}
			viewports[index] = viewport.get();
			count = std::max(count, index + 1);
		}
		if (count == 0) {
			return false;
		}

		Vector2i viewSize = _levelHandler->_gameArea.GetSize();
		const Rectf hudArea = _levelHandler->GetHudGameArea();

		SplitscreenLayout::Settings settings = {};
		settings.ViewSize = viewSize;
		settings.MaxSharedZoom = _maxSharedZoom;
		settings.MaxSplitZoom = _maxSplitZoom;
		settings.HudSize = hudArea.GetSize();
		settings.HudSafeArea = PreferencesCache::ApplySafeArea(Rectf(0.0f, 0.0f, (float)_levelHandler->_viewSize.X, (float)_levelHandler->_viewSize.Y), _levelHandler->_viewSize);
		settings.HudSafeArea.Intersect(hudArea);
		settings.HudSafeArea.X -= hudArea.X;
		settings.HudSafeArea.Y -= hudArea.Y;
		if (_levelHandler->_hud != nullptr) {
			_levelHandler->_hud->GetSharedElementAreas(arrayView(settings.HudSharedAreas));
			for (Rectf& area : settings.HudSharedAreas) {
				area.X -= hudArea.X;
				area.Y -= hudArea.Y;
			}
		}
		settings.AllowNarrowHud = _levelHandler->IsCooperativeGame();
		settings.IsHudFixed = !PreferencesCache::AdaptiveHud;
		_layout.Update(settings, ArrayView<const SplitscreenLayout::ViewInput>(inputs, count), timeMult);

		// Views that end up at the same pixel are the same view
		Vector2f cameras[MaxViews];
		std::int32_t same[MaxViews];
		for (std::int32_t i = 0; i < count; i++) {
			same[i] = i;
			if (viewports[i] == nullptr) {
				continue;
			}
			cameras[i] = _layout.GetCamera(i);
			if (!PreferencesCache::UnalignedViewport) {
				cameras[i] = Vector2f(floorFast(cameras[i].X), floorFast(cameras[i].Y));
			}
			for (std::int32_t j = 0; j < i; j++) {
				if (viewports[j] != nullptr && same[j] == j && cameras[i] == cameras[j]) {
					same[i] = j;
					break;
				}
			}
		}

		const Vector2f halfWorld = viewSize.As<float>() * 0.5f * _layout.GetZoom();
		for (std::int32_t i = 0; i < count; i++) {
			PlayerViewport* viewport = viewports[i];
			if (viewport == nullptr) {
				continue;
			}

			Vector2f shake = Vector2f::Zero;
			float ambientLight = 0.0f, weight = 0.0f;
			bool hasCell = false;
			Rectf cell;
			for (std::int32_t j = 0; j < count; j++) {
				if (viewports[j] == nullptr) {
					continue;
				}
				if (same[j] == same[i]) {
					// One shake for everybody in the view, the strongest
					const Vector2f otherShake = viewports[j]->_shakeOffset + viewports[j]->_legacyQuakeShown;
					if (shake.SqrLength() < otherShake.SqrLength()) {
						shake = otherShake;
					}
					const Rectf otherCell = _layout.GetCellBounds(j);
					if (otherCell.W > 0.0f && otherCell.H > 0.0f) {
						if (hasCell) {
							cell.Union(otherCell);
						} else {
							cell = otherCell;
							hasCell = true;
						}
					}
				}
				if (!inputs[j].IsWaiting || i == j) {
					const float distance = (_layout.GetCamera(i) - _layout.GetCamera(j)).Length() / AmbientBlendDistance;
					const float t = 1.0f - std::min(distance, 1.0f);
					const float blend = t * t * (3.0f - 2.0f * t) * (inputs[j].IsWaiting ? 0.001f : 1.0f);
					ambientLight += viewports[j]->_ambientLight.W * blend;
					weight += blend;
				}
			}

			viewport->_isCellShown = (same[i] == i && hasCell);
			viewport->_cellZoom = _layout.GetZoom();
			viewport->_cellAmbientLight = ambientLight / weight;
			viewport->PlaceCellCamera(cameras[i], shake);
			viewport->_cellArea = (viewport->_isCellShown
				? Rectf(cameras[i].X + cell.X * halfWorld.X, cameras[i].Y + cell.Y * halfWorld.Y, cell.W * halfWorld.X, cell.H * halfWorld.Y) : Rectf());
			const Rectf area = _layout.GetHudArea(i);
			viewport->_cellHudArea = Rectf(hudArea.X + std::round(area.X), hudArea.Y + std::round(area.Y), std::round(area.W), std::round(area.H));
			for (std::int32_t j = 0; j < SplitscreenHud::ElementCount; j++) {
				const Rectf part = _layout.GetHudElementArea(i, (HudElement)j);
				viewport->_cellHudElements[j] = Rectf(hudArea.X + std::round(part.X), hudArea.Y + std::round(part.Y), part.W, part.H);
			}
		}

		// Which views are rendered
		bool isChanged = false;
		for (std::int32_t i = 0; i < MaxViews; i++) {
			View& view = _views[i];
			PlayerViewport* viewport = (i < count ? viewports[i] : nullptr);
			if (view.Viewport != viewport) {
				isChanged |= view.IsRendered;
				view = {};
				view.Viewport = viewport;
			}
			if (viewport == nullptr) {
				continue;
			}
			if (same[i] == i && viewport->_isCellShown) {
				view.UnusedTime = 0.0f;
				if (!view.IsRendered) {
					view.IsRendered = true;
					// Nothing else can be shown at the beginning
					view.RenderedFrames = (_isPrepared ? 0 : PreparedFrames);
					isChanged = true;
				} else if (timeMult > 0.0f) {
					view.RenderedFrames = std::min(view.RenderedFrames + 1, PreparedFrames);
				}
			} else if (view.IsRendered) {
				view.UnusedTime += timeMult;
				if (view.UnusedTime >= UnusedDuration) {
					view.IsRendered = false;
					view.RenderedFrames = 0;
					isChanged = true;
				}
			}
		}
		_isPrepared = true;

		for (std::int32_t i = 0; i < count; i++) {
			if (viewports[i] == nullptr) {
				continue;
			}
			std::int32_t source = same[i];
			if (_views[source].RenderedFrames < PreparedFrames) {
				// The nearest one that is ready, it's only for a while and usually almost the same
				float nearest = FLT_MAX;
				for (std::int32_t j = 0; j < count; j++) {
					if (viewports[j] != nullptr && _views[j].RenderedFrames >= PreparedFrames) {
						const float distance = (cameras[j] - cameras[i]).SqrLength();
						if (nearest > distance) {
							nearest = distance;
							source = j;
						}
					}
				}
			}
			_views[i].Source = source;
		}

		// Only what is shown has to be rescaled, with a few pixels more for the overlap of the cells
		const Vector2f margin = Vector2f(2.0f, 2.0f) / viewSize.As<float>();
		for (std::int32_t i = 0; i < count; i++) {
			if (viewports[i] == nullptr) {
				continue;
			}
			Rectf part;
			for (std::int32_t j = 0; j < count; j++) {
				const Rectf cell = (viewports[j] != nullptr && _views[j].Source == i ? _layout.GetCellBounds(j) : Rectf());
				if (cell.W > 0.0f && cell.H > 0.0f) {
					const Rectf cellPart = Rectf((cell.X + 1.0f) * 0.5f - margin.X, (cell.Y + 1.0f) * 0.5f - margin.Y,
						cell.W * 0.5f + 2.0f * margin.X, cell.H * 0.5f + 2.0f * margin.Y);
					if (part.W > 0.0f) {
						part.Union(cellPart);
					} else {
						part = cellPart;
					}
				}
			}
			viewports[i]->UpdateRescaledCell(part);
		}
		return isChanged;
	}

	bool DynamicSplitscreen::IsRendered(const PlayerViewport* viewport) const
	{
		for (const View& view : _views) {
			if (view.Viewport == viewport) {
				return view.IsRendered;
			}
		}
		return false;
	}

	RenderCommand* DynamicSplitscreen::PrepareCell(CellMesh& mesh, const Vector2f* points, std::int32_t count, const Rectf& area, const Texture& texture, Vector2f textureScale, std::uint16_t z, const Colorf& color, bool blending)
	{
		// The cell is convex, so the strip goes from one side to the other
		std::int32_t first = 0, last = count;
		for (std::int32_t p = 0; p < count; p++) {
			const Vector2f point = points[(p % 2) == 0 ? first++ : --last];
			float* vertex = &mesh.Vertices[p * 4];
			vertex[0] = area.X + (point.X + 1.0f) * 0.5f * area.W;
			vertex[1] = area.Y + (point.Y + 1.0f) * 0.5f * area.H;
			vertex[2] = 0.5f + point.X * textureScale.X;
			vertex[3] = 0.5f + point.Y * textureScale.Y;
		}

		RenderCommand& command = mesh.Command;
		if (command.GetMaterial().SetShaderProgramType(Material::ShaderProgramType::MeshSprite)) {
			command.GetMaterial().ReserveUniformsDataMemory();
			auto* textureUniform = command.GetMaterial().Uniform(Material::TextureUniformName);
			if (textureUniform != nullptr && textureUniform->GetIntValue(0) != 0) {
				textureUniform->SetIntValue(0); // GL_TEXTURE0
			}
		}
		// Only commands with blending are drawn in the order of their layers
		command.GetMaterial().SetBlendingEnabled(true);
		if (blending) {
			command.GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);
		} else {
			command.GetMaterial().SetBlendingFactors(BlendingFactor::One, BlendingFactor::Zero);
		}
		command.GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, count);
		command.GetGeometry().SetElementsPerVertex(4);
		command.GetGeometry().SetHostVertexPointer(mesh.Vertices);

		auto* instanceBlock = command.GetInstanceBlock();
		instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(1.0f, 0.0f, 1.0f, 0.0f);
		instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(1.0f, 1.0f);
		instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(color.Data());

		command.SetTransformation(Matrix4x4f::Identity);
		command.SetLayer(z);
		command.GetMaterial().SetTexture(0, texture);
		return &command;
	}

	Vector2f DynamicSplitscreen::GetViewTextureScale() const
	{
		// A view is larger than what is shown of it, the rest is there only for the zoom
		Vector2i viewSize = _levelHandler->_gameArea.GetSize();
		return viewSize.As<float>() * _layout.GetZoom() * 0.5f / GetRenderedViewSize(viewSize, _maxSplitZoom).As<float>();
	}

	std::int32_t DynamicSplitscreen::GetShownCell(std::int32_t index, Vector2f(&points)[SplitscreenLayout::MaxCellPoints], bool overlap) const
	{
		if (_views[index].Viewport == nullptr) {
			return 0;
		}

		// If there's only one view, nothing has to be cut
		std::int32_t first = -1;
		bool isShared = true;
		for (std::int32_t i = 0; i < MaxViews; i++) {
			if (_views[i].Viewport == nullptr) {
				continue;
			}
			if (first < 0) {
				first = i;
			} else if (_views[i].Source != _views[first].Source) {
				isShared = false;
				break;
			}
		}
		if (isShared) {
			if (index != first) {
				return 0;
			}
			points[0] = Vector2f(-1.0f, -1.0f);
			points[1] = Vector2f(1.0f, -1.0f);
			points[2] = Vector2f(1.0f, 1.0f);
			points[3] = Vector2f(-1.0f, 1.0f);
			return 4;
		}

		// Each one goes on by a pixel under those drawn after it, so there are no holes between them
		return _layout.GetCell(index, points, (overlap ? Vector2f(2.0f, 2.0f) / _levelHandler->_gameArea.GetSize().As<float>() : Vector2f::Zero));
	}

	template<typename Callback>
	void DynamicSplitscreen::DrawDividers(PolylineRenderer& renderer, const Rectf& area, std::uint16_t z, float visibility, Callback&& callback)
	{
		// Pixels of the area, the line gets thinner as it fades out
		constexpr float MinHalfThickness = 0.8f;
		constexpr float MaxHalfThickness = 2.0f;

		renderer.BeginFrame();
		SplitscreenLayout::Divider dividers[MaxViews * (MaxViews - 1) / 2];
		const std::int32_t count = _layout.GetDividers(dividers);
		for (std::int32_t i = 0; i < count; i++) {
			const auto& divider = dividers[i];
			Vector2f points[2] = {
				Vector2f(area.X + (divider.From.X + 1.0f) * 0.5f * area.W, area.Y + (divider.From.Y + 1.0f) * 0.5f * area.H),
				Vector2f(area.X + (divider.To.X + 1.0f) * 0.5f * area.W, area.Y + (divider.To.Y + 1.0f) * 0.5f * area.H)
			};
			// A bit longer, so there's no notch where more of them meet or at the edge of the screen
			const Vector2f direction = (points[1] - points[0]).Normalized();
			const float halfThickness = lerp(MinHalfThickness, MaxHalfThickness, divider.Visibility);
			points[0] -= direction * halfThickness;
			points[1] += direction * halfThickness;
			if (auto* command = renderer.Draw(ArrayView<const Vector2f>(points, 2), Vector2f::Zero, halfThickness, z, Colorf(0.0f, 0.0f, 0.0f, divider.Visibility * visibility))) {
				callback(command);
			}
		}
	}

	bool DynamicSplitscreen::OnDraw(RenderQueue& renderQueue)
	{
		const Rectf area = _levelHandler->_gameArea.As<float>();
		for (std::int32_t i = 0; i < MaxViews; i++) {
			Vector2f points[SplitscreenLayout::MaxCellPoints];
			const std::int32_t count = GetShownCell(i, points, true);
			if (count == 0) {
				continue;
			}
			const PlayerViewport* source = _views[_views[i].Source].Viewport;
			bool isRescaled = false;
			const Texture* image = (source != nullptr ? source->GetCellImage(isRescaled) : nullptr);
			if (image != nullptr) {
				renderQueue.AddCommand(PrepareCell(_cells[i], points, count, area, *image, isRescaled ? Vector2f(0.5f, 0.5f) : GetViewTextureScale(),
					(std::uint16_t)i, Colorf::White, false));
			}
		}

		DrawDividers(_dividers, area, MaxViews, 1.0f, [&renderQueue](RenderCommand* command) {
			renderQueue.AddCommand(command);
		});
		return true;
	}

	void DynamicSplitscreen::DrawMenuBackground(UI::Canvas* canvas, std::uint16_t z, float visibility)
	{
		const Rectf area = _levelHandler->GetHudGameArea();
		// Opaque and white in the middle
		const Texture& solidTexture = _menuDividers.GetFeatherTexture();
		for (std::int32_t i = 0; i < MaxViews; i++) {
			Vector2f points[SplitscreenLayout::MaxCellPoints];
			// Without the overlap, it could be seen in what is only partly opaque
			const std::int32_t count = GetShownCell(i, points, false);
			if (count == 0) {
				continue;
			}
			const PlayerViewport* source = _views[_views[i].Source].Viewport;
			Texture* blurTexture = (source != nullptr ? source->GetBlurredTarget() : nullptr);
			if (blurTexture != nullptr) {
				canvas->DrawRenderCommand(PrepareCell(_menuCells[i], points, count, area, *blurTexture, GetViewTextureScale(), z,
					Colorf(0.5f, 0.5f, 0.5f, std::min(visibility, 1.0f)), true));
			} else {
				canvas->DrawRenderCommand(PrepareCell(_menuCells[i], points, count, area, solidTexture, Vector2f::Zero, z,
					Colorf(0.0f, 0.0f, 0.0f, std::min(visibility, 0.7f)), true));
			}
			if (source != nullptr) {
				const Vector4f ambientLight = source->GetShownAmbientLight();
				if (ambientLight.W < 1.0f) {
					canvas->DrawRenderCommand(PrepareCell(_menuCells[MaxViews + i], points, count, area, solidTexture, Vector2f::Zero, z + 2,
						Colorf(ambientLight.X, ambientLight.Y, ambientLight.Z, (1.0f - powf(ambientLight.W, 1.6f)) * std::min(visibility, 1.0f)), true));
				}
			}
		}

		DrawDividers(_menuDividers, area, z + 4, 0.5f * std::min(visibility, 1.0f), [canvas](RenderCommand* command) {
			canvas->DrawRenderCommand(command);
		});
	}
}

#endif