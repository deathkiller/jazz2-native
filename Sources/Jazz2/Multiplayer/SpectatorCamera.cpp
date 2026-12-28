#include "SpectatorCamera.h"

#if defined(WITH_MULTIPLAYER)

#include "AdminClient.h"
#include "MpLevelHandler.h"
#include "NetworkManager.h"
#include "../Actors/Multiplayer/MpPlayer.h"
#include "../Rendering/PlayerViewport.h"
#include "../UI/InGameConsole.h"
#include "../../nCine/Application.h"
#include "../../nCine/Base/FrameTimer.h"
#include "../../nCine/Input/IInputManager.h"
#include "../../nCine/Input/JoyMapping.h"

#include <algorithm>
#include <cmath>

namespace Jazz2::Multiplayer
{
	namespace
	{
		// How far the pointer has to move to drag the view, in pixels of the view
		constexpr float DragDistance = 5.0f;
		constexpr float DoubleClickSecs = 0.35f;
		constexpr float CursorSecs = 3.0f;
	}

	SpectatorCamera::SpectatorCamera(MpLevelHandler& levelHandler)
		: _levelHandler(levelHandler), _isActive(false), _isPointerDown(false), _isDragged(false), _isCursorShown(false), _isZoomedByGamepad(false),
			_pointerButton(MouseButton::Left), _followedActorId(MpLevelHandler::SpectateFreeCamera), _hoveredActorId(MpLevelHandler::SpectateFreeCamera)
	{
		_camera.SetScaleLimits(MinScale, MaxScale, 0.9f);
	}

	SpectatorCamera::~SpectatorCamera()
	{
		if (_client != nullptr) {
			_client->SetPlayersNeeded(false);
		}
	}

	Rendering::PlayerViewport* SpectatorCamera::GetViewport() const
	{
		// In splitscreen, everybody would have to have a pointer of their own
		return (_levelHandler._assignedViewports.size() == 1 ? _levelHandler._assignedViewports[0].get() : nullptr);
	}

	Actors::Multiplayer::MpPlayer* SpectatorCamera::GetPlayer() const
	{
		auto* viewport = GetViewport();
		return (viewport != nullptr ? runtime_cast<Actors::Multiplayer::MpPlayer>(viewport->GetTargetActor()) : nullptr);
	}

	bool SpectatorCamera::IsAvailable() const
	{
		auto* player = GetPlayer();
		if (_levelHandler._isLocalSession || player == nullptr || _levelHandler._pauseMenu != nullptr) {
			return false;
		}
		auto peerDesc = player->GetPeerDescriptor();
		return (peerDesc != nullptr && (peerDesc->IsSpectating & SpectateMode::Mask) != SpectateMode::None &&
			HasAdminRights(_levelHandler._networkManager->GetAdminClient()->GetRights(), AdminRights::Spectate));
	}

	bool SpectatorCamera::ShowsPlayerTags() const
	{
		return IsAvailable();
	}

	std::uint32_t SpectatorCamera::GetMarkedActorId() const
	{
#if defined(WITH_ADMIN_PANEL)
		if (std::uint32_t actorId = _levelHandler._root->GetAdministeredPlayer()) {
			return actorId;
		}
#endif
		return _hoveredActorId;
	}

	bool SpectatorCamera::IsCursorNeeded() const
	{
		return _isCursorShown;
	}

	Vector2f SpectatorCamera::PointerToView(const Rendering::PlayerViewport& viewport, Vector2f pointerPos) const
	{
		// The game draws its view at its own size, scaled up to the window
		Vector2i viewSize = _levelHandler.GetViewSize();
		Rectf bounds = viewport.GetHudBounds();
		float toView = std::max(float(viewport.GetViewportSize().X), 1.0f) / std::max(bounds.W, 1.0f);
		return Vector2f(pointerPos.X * viewSize.X - bounds.X, pointerPos.Y * viewSize.Y - bounds.Y) * toView;
	}

	void SpectatorCamera::Activate(const Rendering::PlayerViewport& viewport)
	{
		if (_isActive) {
			return;
		}
		_isActive = true;
		_camera.SetView(viewport.GetViewportSize(), 1.0f);
		Recti bounds = _levelHandler.GetLevelBounds();
		_camera.SetLevelBounds(Rectf(float(bounds.X), float(bounds.Y), float(bounds.W), float(bounds.H)));
		_camera.JumpTo(viewport.GetCameraCenter(), 1.0f);
		_followedActorId = _levelHandler._spectateFollowActorId;
		_lastCenter = _camera.GetCenter();
		if (auto* player = GetPlayer()) {
			_lastPlayerPos = player->GetPos();
			_centerOffset = _lastCenter - _lastPlayerPos;
		}
	}

	void SpectatorCamera::UpdatePlayer(Actors::Multiplayer::MpPlayer& player)
	{
		if (!_camera.IsZooming() && !_isZoomedByGamepad) {
			Recti bounds = _levelHandler.GetLevelBounds();
			Vector2f pos = _lastPlayerPos + _camera.GetCenter() - _lastCenter;
			player.MoveSpectator(Vector2f(std::clamp(pos.X, float(bounds.X), float(bounds.X + bounds.W)), std::clamp(pos.Y, float(bounds.Y), float(bounds.Y + bounds.H))));
		}
	}

	void SpectatorCamera::Finish(Actors::Multiplayer::MpPlayer& player)
	{
		// The view can also be moved by zooming out at one place and in at another one
		constexpr float MaxDifference = 8.0f;

		if (_levelHandler._spectateFollowActorId == MpLevelHandler::SpectateFreeCamera &&
			(_camera.GetCenter() - player.GetPos() - _centerOffset).Length() > MaxDifference) {
			player.MoveSpectator(_camera.GetCenter());
		}
		Reset();
	}

	void SpectatorCamera::Reset()
	{
		if (_isActive) {
			_isActive = false;
			_isPointerDown = false;
			_isDragged = false;
			_camera.Stop();
			if (auto* viewport = GetViewport()) {
				viewport->SetFollowCamera();
			}
		}
	}

	void SpectatorCamera::OnMouseDown(const MouseEvent& event)
	{
		if (_isPointerDown || !IsAvailable() || (event.Button != MouseButton::Left && event.Button != MouseButton::Right && event.Button != MouseButton::Middle)) {
			return;
		}
		_isPointerDown = true;
		_isDragged = false;
		_pointerButton = event.Button;
		_pointerDownPos = _pointerPos;
		_pointerMoveTime = TimeStamp::Now();
	}

	void SpectatorCamera::OnMouseUp(const MouseEvent& event)
	{
		if (!_isPointerDown || event.Button != _pointerButton) {
			return;
		}
		_isPointerDown = false;
		if (_isDragged) {
			_isDragged = false;
			_camera.EndDrag();
			return;
		}
		if (!IsAvailable() || event.Button == MouseButton::Middle) {
			return;
		}

#if defined(WITH_ADMIN_PANEL)
		if (_hoveredActorId != MpLevelHandler::SpectateFreeCamera) {
			_levelHandler._root->ShowPlayerAdministration(_hoveredActorId, _pointerPos);
			_hoveredActorId = MpLevelHandler::SpectateFreeCamera;
			return;
		}
#endif
		if (event.Button == MouseButton::Left) {
			if (_isActive && _lastClickTime.GetSecondsSince() < DoubleClickSecs) {
				_camera.ZoomTo(PointerToView(*GetViewport(), _pointerPos), 1.0f);
			}
			_lastClickTime = TimeStamp::Now();
		}
	}

	void SpectatorCamera::OnMouseMove(const MouseState& state)
	{
		auto& gfxDevice = theApplication().GetGfxDevice();
		Vector2f pointerPos(state.X / std::max(float(gfxDevice.GetWidth()), 1.0f), state.Y / std::max(float(gfxDevice.GetHeight()), 1.0f));
		if (pointerPos == _pointerPos) {
			return;
		}
		_pointerPos = pointerPos;
		_pointerMoveTime = TimeStamp::Now();

		auto* viewport = GetViewport();
		if (!_isPointerDown || viewport == nullptr || !IsAvailable()) {
			return;
		}
		Vector2f viewPos = PointerToView(*viewport, _pointerPos);
		if (!_isDragged) {
			Vector2f viewDownPos = PointerToView(*viewport, _pointerDownPos);
			if ((viewPos - viewDownPos).Length() < DragDistance) {
				return;
			}
			// The view belongs to the pointer now, not to the followed player
			_isDragged = true;
			_levelHandler.StopSpectateFollow();
			Activate(*viewport);
			_followedActorId = MpLevelHandler::SpectateFreeCamera;
			_camera.BeginDrag(viewDownPos);
		}
		_camera.DragTo(viewPos);
	}

	void SpectatorCamera::OnMouseWheel(const ScrollEvent& event)
	{
		auto* viewport = GetViewport();
		if (viewport == nullptr || event.Y == 0.0f || !IsAvailable()) {
			return;
		}
		_pointerMoveTime = TimeStamp::Now();
		Activate(*viewport);
		_camera.ZoomSteps(PointerToView(*viewport, _pointerPos), event.Y);
	}

	void SpectatorCamera::UpdateGamepad(float timeMult)
	{
		constexpr float DeadZone = 0.3f;
		// Part of the scale it changes by in a frame, with the stick all the way
		constexpr float Speed = 0.025f;

		auto& input = theApplication().GetInputManager();
		float zoom = 0.0f;
		for (std::int32_t i = 0; i < JoyMapping::MaxNumJoysticks; i++) {
			if (input.IsJoyMapped(i)) {
				float value = input.GetJoyMappedState(i).GetAxisValue(AxisName::RightY);
				if (std::abs(value) > std::abs(zoom)) {
					zoom = value;
				}
			}
		}

		auto* viewport = GetViewport();
		Vector2f viewCenter = viewport->GetViewportSize().As<float>() * 0.5f;
		if (std::abs(zoom) > DeadZone) {
			Activate(*viewport);
			_isZoomedByGamepad = true;
			// Up is closer
			_camera.ZoomBy(viewCenter, std::exp(-zoom * Speed * timeMult));
		} else if (_isZoomedByGamepad) {
			_isZoomedByGamepad = false;
			if (std::abs(_camera.GetScale() - 1.0f) < 0.08f) {
				// Nobody would hit the usual size exactly
				_camera.ZoomTo(viewCenter, 1.0f);
			}
		}
	}

#if defined(WITH_ADMIN_PANEL)
	void SpectatorCamera::UpdateHoveredPlayer(const Rendering::PlayerViewport& viewport)
	{
		// How far from the player the pointer can be, in pixels of the view, a player is small in a large view
		constexpr float MinDistance = 16.0f;
		constexpr float PlayerSize = 24.0f;

		_hoveredActorId = MpLevelHandler::SpectateFreeCamera;
		if (!_isCursorShown || _isDragged || _levelHandler._root->IsPointerOverAdministration() ||
			!HasAdminRights(_levelHandler._networkManager->GetAdminClient()->GetRights(), AdminRights::Players)) {
			return;
		}
		SmallVector<std::uint32_t, 0> candidates;
		_levelHandler.CollectSpectateFollowCandidates(candidates);
		Vector2f pointerPos = PointerToView(viewport, _pointerPos);
		float bestDistance = std::max(MinDistance, PlayerSize * viewport.GetCameraScale());
		for (std::uint32_t actorId : candidates) {
			Vector2f pos;
			if (_levelHandler.TryGetSpectatablePlayerPos(actorId, pos)) {
				float distance = (viewport.WorldToView(pos) - pointerPos).Length();
				if (distance < bestDistance) {
					bestDistance = distance;
					_hoveredActorId = actorId;
				}
			}
		}
	}
#endif

	void SpectatorCamera::UpdatePlayerData()
	{
		// Health and ping are known only to the server, and so is what can be done with a player that is clicked
		bool areNeeded = IsAvailable();
		if (areNeeded && _client == nullptr) {
			_client = _levelHandler._networkManager->GetAdminClient();
		}
		if (_client == nullptr) {
			return;
		}
		_client->SetPlayersNeeded(areNeeded);
#if defined(WITH_ADMIN_PANEL)
		if (_levelHandler._root->IsAdministrationOpen()) {
			// It updates the client itself
			return;
		}
#endif
		if (areNeeded) {
			_client->Update();
			if (_pointerMoveTime.GetSecondsSince() < 1.0f) {
				_client->KeepActive();
			}
		}
	}

	void SpectatorCamera::Update(float timeMult)
	{
		bool isAvailable = IsAvailable();
		bool isCursorShown = (isAvailable && (_isPointerDown || (_pointerPos != Vector2f::Zero && _pointerMoveTime.GetSecondsSince() < CursorSecs)));
		if (_isCursorShown != isCursorShown) {
			_isCursorShown = isCursorShown;
			_levelHandler._root->ApplyCursorPolicy();
		}
		if (!isAvailable) {
			Reset();
			_hoveredActorId = MpLevelHandler::SpectateFreeCamera;
			UpdatePlayerData();
			return;
		}

		auto* viewport = GetViewport();
		bool isInputTaken = _levelHandler._console->IsVisible();
#if defined(WITH_ADMIN_PANEL)
		isInputTaken |= _levelHandler._root->IsInputTakenByAdministration(true);
#endif
		if (!isInputTaken) {
			UpdateGamepad(timeMult);
		}
		if (_isActive) {
			auto* player = GetPlayer();
			_camera.SetView(viewport->GetViewportSize(), 1.0f);

			Vector2f followedPos;
			bool isFollowing = _levelHandler.GetSpectateFollowPlayerPos(followedPos);
			std::uint32_t followedActorId = _levelHandler._spectateFollowActorId;
			if (isFollowing) {
				if (_followedActorId != followedActorId) {
					_camera.FlyTo(followedPos, _camera.GetTargetScale());
				} else if (!_camera.IsFlying()) {
					// In whole pixels as the player is drawn
					_camera.SetCenter(Vector2f(std::floor(followedPos.X), std::floor(followedPos.Y)));
				}
			} else {
				// The movement keys move the player, which is a longer way the more of the level is shown
				Vector2f delta = player->GetPos() - _lastPlayerPos;
				if (delta != Vector2f::Zero) {
					_camera.PanBy(delta);
				}
			}
			_followedActorId = followedActorId;

			_camera.Update(timeMult);
			if (!isFollowing) {
				UpdatePlayer(*player);
			}
			_lastPlayerPos = player->GetPos();
			_lastCenter = _camera.GetCenter();

			if (_camera.GetScale() == 1.0f && !_camera.IsMoving() && !_isPointerDown) {
				Finish(*player);
			} else {
				viewport->SetFreeCamera(_camera.GetCenter(), _camera.GetScale(), true);
			}
		}
#if defined(WITH_ADMIN_PANEL)
		UpdateHoveredPlayer(*viewport);
#endif
		UpdatePlayerData();
	}
}

#endif
