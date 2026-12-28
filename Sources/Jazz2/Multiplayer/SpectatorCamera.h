#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../Rendering/FreeCamera.h"
#include "../../nCine/Base/TimeStamp.h"
#include "../../nCine/Input/InputEvents.h"

#include <memory>

namespace Jazz2::Actors::Multiplayer
{
	class MpPlayer;
}

namespace Jazz2::Rendering
{
	class PlayerViewport;
}

namespace Jazz2::Multiplayer
{
	class AdminClient;
	class MpLevelHandler;

	/**
		@brief Camera of an admin who spectates

		The view can be zoomed and dragged. Until it's used, the ordinary camera of a spectator stays, and it's back again once
		the view has its usual size. Only what is shown changes, the level behaves the same however large the view is. Only
		those with @ref AdminRights::Spectate have it, and players can be clicked only with @ref AdminRights::Players.
	*/
	class SpectatorCamera
	{
	public:
		/** @brief Smallest scale, the view is then four times as wide as usual */
		static constexpr float MinScale = 0.25f;
		/** @brief Largest scale */
		static constexpr float MaxScale = 3.0f;

		/** @brief Creates a new instance */
		explicit SpectatorCamera(MpLevelHandler& levelHandler);
		~SpectatorCamera();

		SpectatorCamera(const SpectatorCamera&) = delete;
		SpectatorCamera& operator=(const SpectatorCamera&) = delete;

		/** @brief Returns `true` if the player can use the camera right now */
		bool IsAvailable() const;
		/** @brief Returns `true` if the view is placed by the camera, otherwise by the ordinary one */
		bool IsActive() const {
			return _isActive;
		}
		/** @brief Returns `true` if players are drawn with their names, health and ping over the view instead of only names in the level */
		bool ShowsPlayerTags() const;
		/** @brief Returns the actor ID of the player whose menu is shown, or of the one under the pointer who can be clicked, or `UINT32_MAX` if there's none */
		std::uint32_t GetMarkedActorId() const;
		/** @brief Returns `true` if the cursor should be shown, because the pointer was moved lately */
		bool IsCursorNeeded() const;

		/** @brief Called when a mouse button is pressed */
		void OnMouseDown(const MouseEvent& event);
		/** @brief Called when a mouse button is released */
		void OnMouseUp(const MouseEvent& event);
		/** @brief Called when the mouse moves */
		void OnMouseMove(const MouseState& state);
		/** @brief Called when the wheel is turned */
		void OnMouseWheel(const ScrollEvent& event);

		/** @brief Places the view, called in every frame before the ordinary camera is updated */
		void Update(float timeMult);
		/** @brief Goes back to the ordinary camera */
		void Reset();

	private:
		MpLevelHandler& _levelHandler;
		Rendering::FreeCamera _camera;
		bool _isActive;
		bool _isPointerDown;
		bool _isDragged;
		bool _isCursorShown;
		bool _isZoomedByGamepad;
		std::shared_ptr<AdminClient> _client;		// Set once data of the players were needed, see UpdatePlayerData()
		MouseButton _pointerButton;
		Vector2f _pointerPos;			// Part of the window, from 0 to 1
		Vector2f _pointerDownPos;
		TimeStamp _pointerMoveTime;
		TimeStamp _lastClickTime;
		Vector2f _lastPlayerPos;
		Vector2f _lastCenter;
		Vector2f _centerOffset;			// Of the center of the view from the player, before it was zoomed
		std::uint32_t _followedActorId;
		std::uint32_t _hoveredActorId;

		Rendering::PlayerViewport* GetViewport() const;
		Actors::Multiplayer::MpPlayer* GetPlayer() const;
		// Converts a part of the window to pixels of the view of the player
		Vector2f PointerToView(const Rendering::PlayerViewport& viewport, Vector2f pointerPos) const;
		void Activate(const Rendering::PlayerViewport& viewport);
		// Moves the player as far as the view was moved, but not by zooming, because what is around it wakes up
		void UpdatePlayer(Actors::Multiplayer::MpPlayer& player);
		// Goes back to the ordinary camera where the view is
		void Finish(Actors::Multiplayer::MpPlayer& player);
		void UpdateGamepad(float timeMult);
#if defined(WITH_ADMIN_PANEL)
		void UpdateHoveredPlayer(const Rendering::PlayerViewport& viewport);
#endif
		void UpdatePlayerData();
	};
}

#endif
