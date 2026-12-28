#include "DrawableNode.h"
#include "RenderQueue.h"
#include "RenderResources.h"
#include "Viewport.h"
#include "../Application.h"
#include "RenderStatistics.h"
#include "../tracy.h"

namespace nCine
{
	const Vector2f DrawableNode::AnchorCenter(0.5f, 0.5f);
	const Vector2f DrawableNode::AnchorBottomLeft(0.0f, 0.0f);
	const Vector2f DrawableNode::AnchorTopLeft(0.0f, 1.0f);
	const Vector2f DrawableNode::AnchorBottomRight(1.0f, 0.0f);
	const Vector2f DrawableNode::AnchorTopRight(1.0f, 1.0f);

	DrawableNode::DrawableNode(SceneNode* parent, float xx, float yy)
		: SceneNode(parent, xx, yy), _width(0.0f), _height(0.0f),
		_renderCommand(),
		_lastFrameRendered(0)
	{
		_renderCommand.SetIdSortKey(GetId());
	}

	DrawableNode::DrawableNode(SceneNode* parent, Vector2f position)
		: DrawableNode(parent, position.X, position.Y)
	{
	}

	DrawableNode::DrawableNode(SceneNode* parent)
		: DrawableNode(parent, 0.0f, 0.0f)
	{
	}

	DrawableNode::DrawableNode()
		: DrawableNode(nullptr, 0.0f, 0.0f)
	{
	}

	DrawableNode::~DrawableNode() = default;

	//DrawableNode::DrawableNode(DrawableNode&&) = default;

	//DrawableNode& DrawableNode::operator=(DrawableNode&&) = default;

	bool DrawableNode::OnDraw(RenderQueue& renderQueue)
	{
		// Skip rendering a zero area drawable node
		if (_width == 0.0f || _height == 0.0f)
			return false;

		Application& app = theApplication();
		const bool cullingEnabled = app.GetRenderingSettings().CullingEnabled;

		bool overlaps = false;
		if (cullingEnabled && _lastFrameRendered == app.GetFrameCount()) {
			// This frame one of the viewports in the chain might overlap this node
			const Viewport* viewport = RenderResources::GetCurrentViewport();
			overlaps = _aabb.Overlaps(viewport->GetCullingRect());
		}

		if (!cullingEnabled || overlaps) {
			_renderCommand.SetLayer(_absLayer);
			_renderCommand.SetVisitOrder(_withVisitOrder ? _visitOrderIndex : 0);
			UpdateRenderCommand();
			_dirtyBits.reset(DirtyBitPositions::TransformationUploadBit);
			_dirtyBits.reset(DirtyBitPositions::ColorUploadBit);
			renderQueue.AddCommand(&_renderCommand);
		} else {
#if defined(NCINE_PROFILING)
			RenderStatistics::AddCulledNode();
#endif
			return false;
		}

		return true;
	}

	/**
	 * @note Sets the anchor point relative to the node width and height. To set the anchor point in
	 * pixels use `SetAbsAnchorPoint()` instead.
	 */
	void DrawableNode::SetAnchorPoint(float xx, float yy)
	{
		const float clampedX = std::clamp(xx, 0.0f, 1.0f);
		const float clampedY = std::clamp(yy, 0.0f, 1.0f);
		SetAbsAnchorPoint((clampedX - 0.5f) * GetWidth(), (clampedY - 0.5f) * GetHeight());
	}

	bool DrawableNode::IsBlendingEnabled() const
	{
		return _renderCommand.GetMaterial().IsBlendingEnabled();
	}

	void DrawableNode::SetBlendingEnabled(bool blendingEnabled)
	{
		_renderCommand.GetMaterial().SetBlendingEnabled(blendingEnabled);
	}

	BlendingFactor DrawableNode::GetSrcBlendingFactor() const
	{
		return _renderCommand.GetMaterial().GetSrcBlendingFactor();
	}

	BlendingFactor DrawableNode::GetDestBlendingFactor() const
	{
		return _renderCommand.GetMaterial().GetDestBlendingFactor();
	}

	namespace
	{
		struct BlendingPresetFactors
		{
			DrawableNode::BlendingPreset Preset;
			BlendingFactor Src;
			BlendingFactor Dest;
		};

		// One table for both directions. The multiplayer blending sync writes what blendingPreset() reports
		// and replays it through setBlendingPreset() on the far side, so the mapping has to round-trip - and a
		// hand-written reverse of the switch is exactly the kind of pair no compiler cross-checks: adding a
		// preset would still warn about the unhandled `switch` case while silently reporting the new mode as
		// `Alpha` here, and every additive object in an online game would draw with plain alpha on clients.
		constexpr BlendingPresetFactors BlendingPresets[] = {
			{ DrawableNode::BlendingPreset::Disabled, BlendingFactor::One, BlendingFactor::Zero },
			{ DrawableNode::BlendingPreset::Alpha, BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha },
			{ DrawableNode::BlendingPreset::PremultipliedAlpha, BlendingFactor::One, BlendingFactor::OneMinusSrcAlpha },
			{ DrawableNode::BlendingPreset::Additive, BlendingFactor::SrcAlpha, BlendingFactor::One },
			{ DrawableNode::BlendingPreset::Multiply, BlendingFactor::DstColor, BlendingFactor::Zero }
		};
	}

	DrawableNode::BlendingPreset DrawableNode::GetBlendingPreset() const
	{
		const BlendingFactor src = GetSrcBlendingFactor();
		const BlendingFactor dest = GetDestBlendingFactor();

		for (const auto& entry : BlendingPresets) {
			if (entry.Src == src && entry.Dest == dest) {
				return entry.Preset;
			}
		}

		// Anything set through setBlendingFactors() has no preset to report, so it falls back to the default
		return BlendingPreset::Alpha;
	}

	void DrawableNode::SetBlendingPreset(BlendingPreset blendingPreset)
	{
		for (const auto& entry : BlendingPresets) {
			if (entry.Preset == blendingPreset) {
				_renderCommand.GetMaterial().SetBlendingFactors(entry.Src, entry.Dest);
				return;
			}
		}
	}

	void DrawableNode::SetBlendingFactors(BlendingFactor srcBlendingFactor, BlendingFactor destBlendingFactor)
	{
		_renderCommand.GetMaterial().SetBlendingFactors(srcBlendingFactor, destBlendingFactor);
	}

	void DrawableNode::UpdateAabb()
	{
		//ZoneScopedC(0x81A861);

		const float width = GetAbsWidth();
		const float height = GetAbsHeight();

		if (_absRotation > MinRotation || _absRotation < -MinRotation) {
			// Calculate max size for any rotation angle, this will create larger bounding boxes but avoids using sin/cos
			const float maxSize = width + height;
			_aabb = Rectf(_absPosition.X - maxSize, _absPosition.Y - maxSize, maxSize * 2, maxSize * 2);
		} else {
			_aabb = Rectf(_absPosition.X, _absPosition.Y, width, height);
		}
	}

	void DrawableNode::UpdateCulling()
	{
		if (!_drawEnabled || _width <= 0 || _height <= 0) {
			return;
		}

		Application& app = theApplication();
		if (app.GetRenderingSettings().CullingEnabled) {
			if (_dirtyBits.test(DirtyBitPositions::AabbBit)) {
				UpdateAabb();
				_dirtyBits.reset(DirtyBitPositions::AabbBit);
			}

			// Check if at least one viewport in the chain overlaps with this node
			const std::uint32_t frameCount = app.GetFrameCount();
			if (_lastFrameRendered < frameCount) {
				const Viewport* viewport = RenderResources::GetCurrentViewport();
				const bool overlaps = _aabb.Overlaps(viewport->GetCullingRect());
				if (overlaps)
					_lastFrameRendered = frameCount;
			}
		}
	}

	DrawableNode::DrawableNode(const DrawableNode& other)
		: SceneNode(other), _width(other._width), _height(other._height), _renderCommand(), _lastFrameRendered(0)
	{
		_renderCommand.SetIdSortKey(GetId());
		SetBlendingEnabled(other.IsBlendingEnabled());
		SetBlendingFactors(other.GetSrcBlendingFactor(), other.GetDestBlendingFactor());
		SetLayer(other.GetLayer());
	}
}
