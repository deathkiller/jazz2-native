#pragma once

#include "SplitscreenLayout.h"	// WITH_DYNAMIC_SPLITSCREEN

#include "../../nCine/Graphics/Camera.h"
#include "../../nCine/Graphics/RenderCommand.h"
#include "../../nCine/Graphics/SceneNode.h"
#include "../../nCine/Graphics/Texture.h"
#include "../../nCine/Graphics/Viewport.h"

#include <memory>

#if defined(WITH_DYNAMIC_SPLITSCREEN) || defined(DOXYGEN_GENERATING_OUTPUT)

namespace Jazz2::Rendering
{
	/**
		@brief Applies a rescale shader to the image of a single player

		Shaders that detect edges have to see the pixels of the game as they are. In a zoomed out splitscreen these are
		smaller than the pixels of the interface, so the image of every player is rescaled on its own to the resolution of
		the output, before it's put together with the others, see @ref UpscaleRenderPass::SetInputRescaled().

		@partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
	*/
	class ViewRescalePass : public SceneNode
	{
	public:
		/** @brief Creates a new instance */
		ViewRescalePass();

		/** @brief Initializes the pass to draw straight into the scene it's attached to */
		void Initialize(Texture* source);
		/**
		 * @brief Initializes the pass to draw into a texture of its own
		 *
		 * @param source      Image to rescale
		 * @param size        Size of the texture in the coordinates of the scene
		 * @param pixelSize   Size of the texture in pixels
		 */
		void Initialize(Texture* source, Vector2i size, Vector2i pixelSize);
		/** @brief Registers the pass into the viewport chain, if it has a texture of its own */
		void Register();

		/** @brief Sets where the whole image is drawn, in the coordinates of the scene */
		void SetDestination(const Rectf& rect) {
			_destination = rect;
		}
		/** @brief Limits the pass to a part of its texture, relative to its size, the rest keeps what it had */
		void SetVisiblePart(const Rectf& part);

		/** @brief Returns the texture of the pass, or `nullptr` if it draws straight into the scene */
		Texture* GetTarget() const {
			return _target.get();
		}

		bool OnDraw(RenderQueue& renderQueue) override;

	private:
		Texture* _source;
		std::unique_ptr<Texture> _target;
		std::unique_ptr<Viewport> _view;
		Camera _camera;
		RenderCommand _renderCommand;
		Rectf _destination;

		void InitializeCommand();
	};
}

#endif
