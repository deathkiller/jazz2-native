#pragma once

#include "../PlayerAction.h"
#include "../../Main.h"
#include "../../nCine/Base/BitArray.h"
#include "../../nCine/Input/InputEvents.h"
#include "../../nCine/Primitives/Vector2.h"

#include <Containers/ArrayView.h>
#include <Containers/SmallVector.h>

using namespace Death::Containers;
using namespace nCine;

namespace Jazz2::UI::Menu
{
	class RemapControlsSection;
}

namespace Jazz2::Input
{
	/**
		@brief Navigation flags for @ref ControlScheme::FetchNavigation()
		
		Restricts which input sources are considered when resolving menu navigation, allowing keyboard
		presses, gamepad presses or both to be taken into account. Supports a bitwise combination of its
		member values.
	*/
	enum class NavigationFlags
	{
		/** @brief None */
		None = 0,
		/** @brief Allow only keyboard key presses */
		AllowKeyboard = 0x01,
		/** @brief Allow only gamepad button presses */
		AllowGamepads = 0x02,
		/** @brief Allow both keyboard and gamepad presses */
		AllowAll = AllowKeyboard | AllowGamepads
	};

	DEATH_ENUM_FLAGS(NavigationFlags);

	/**
		@brief Kind of input device a player used last

		Lets the interface show the bindings of the device the player is actually holding, see
		@ref ControlScheme::FindTarget().
	*/
	enum class InputDeviceType : std::uint8_t
	{
		/** @brief Keyboard */
		Keyboard,
		/** @brief Gamepad */
		Gamepad,
		/** @brief On-screen touch controls */
		Touch
	};

	/**
		@brief Control mapping target
		
		Describes a single bindable input source as opaque packed data, encoding either a keyboard key
		or a gamepad button or axis (including the gamepad index and axis direction). Targets are created
		through @ref ControlScheme::CreateTarget() and compared by their raw value.
	*/
	struct MappingTarget
	{
		/** @brief Opaque data of the target */
		std::uint32_t Data;
	};

	/**
		@brief Control mapping for a particular action
		
		Collects all input targets currently bound to a single player action, so that any one of them can
		trigger it. The control scheme holds one such mapping per player and action.
	*/
	struct ControlSchemeMapping
	{
		/** @brief List of mapping targets */
#if defined(NCINE_HAS_KEYBOARD)
		SmallVector<MappingTarget, 3> Targets;
#else
		// Without a keyboard, none of the default mappings has more than two targets (see ControlScheme::Reset())
		SmallVector<MappingTarget, 2> Targets;
#endif
	};

	/**
		@brief Result returned by @ref ControlScheme::FetchProcessedInput()
		
		Holds the resolved input state of a single local player for the current frame, combining the set
		of pressed actions as a bit mask with a normalized analog movement vector.
	*/
	struct ProcessedInput
	{
		/** @brief Pressed actions */
		std::uint64_t PressedActions;
		/** @brief Movement vector */
		Vector2f Movement;
	};

	/**
		@brief Provides access to a user configured control scheme
		
		Holds the global keyboard and gamepad bindings for all local players and translates raw key and
		gamepad state into processed per-player input and menu navigation. Bindings can be reset to
		defaults and individual mapping targets created for keys, buttons and axes.
	*/
	class ControlScheme
	{
		friend class UI::Menu::RemapControlsSection;

	public:
		ControlScheme() = delete;
		~ControlScheme() = delete;

		/** @{ @name Constants */

		/** @brief Maximum number of supported local players */
#if defined(WITH_MULTIPLAYER)
		static constexpr std::int32_t MaxSupportedPlayers = 4;
#else
		// Local multiplayer (splitscreen) comes with WITH_MULTIPLAYER, so without it the mappings of the other players
		// would only take memory and room in the save
		static constexpr std::int32_t MaxSupportedPlayers = 1;
#endif
		/** @brief Maximum number of supported connected gamepads */
#if defined(DEATH_TARGET_EMSCRIPTEN) || defined(DEATH_TARGET_SWITCH) || defined(DEATH_TARGET_WINDOWS_RT)
		static constexpr std::int32_t MaxConnectedGamepads = 4;
#else
		static constexpr std::int32_t MaxConnectedGamepads = 6;
#endif
		/** @brief Gamepad button that works as @ref PlayerAction::ChangeWeapon in menus, e.g. to remove an assignment */
#if defined(DEATH_TARGET_N64)
		// The Nintendo 64 pad has no Y, and R is what changes weapons on it (see Reset())
		static constexpr ButtonName ChangeWeaponMenuButton = ButtonName::RightBumper;
#else
		static constexpr ButtonName ChangeWeaponMenuButton = ButtonName::Y;
#endif

		/** @} */

		/** @brief Resets all bindings to default */
		static void Reset();

		/** @brief Fetches processed standard input for specified player according to the current bindings */
		static ProcessedInput FetchProcessedInput(std::int32_t playerIndex, const BitArray& pressedKeys, const ArrayView<const JoyMappedState*> joyStates, std::uint64_t prevPressedActions, bool analogAsButtons = true);
		/** @brief Fetches navigation input according to the current bindings */
		static std::uint32_t FetchNavigation(const BitArray& pressedKeys, const ArrayView<const JoyMappedState*> joyStates, NavigationFlags flags = NavigationFlags::AllowAll);

		/** @brief Returns the entire mapping configuration */
		static ArrayView<ControlSchemeMapping> GetAllMappings();
		/** @brief Returns a mapping configuration for a given player index */
		static ArrayView<ControlSchemeMapping> GetMappings(std::int32_t playerIdx);
		/** @brief Returns a gamepad index for a given player index */
		static std::int32_t GetGamepadForPlayer(std::int32_t playerIdx);
		/** @brief Returns `true` if the action of any player is bound the specified target */
		static bool ContainsTarget(PlayerAction action, MappingTarget target);

		/** @brief Creates mapping target for a given key */
		static MappingTarget CreateTarget(Keys key);
		/** @brief Creates mapping target for a given gamepad button */
		static MappingTarget CreateTarget(std::uint32_t gamepadIndex, ButtonName button);
		/** @brief Creates mapping target for a given gamepad axis */
		static MappingTarget CreateTarget(std::uint32_t gamepadIndex, AxisName axis, bool negative = false);

		/** @brief Finds the first target of the action bound to a gamepad if @p gamepad is `true`, or to a key otherwise */
		static bool FindTarget(std::int32_t playerIdx, PlayerAction action, bool gamepad, MappingTarget& result);
		/** @brief Returns `true` if the target is a gamepad button or axis */
		static bool IsGamepadTarget(MappingTarget target);
		/** @brief Returns `true` if the target is a gamepad axis */
		static bool IsGamepadAxisTarget(MappingTarget target);
		/** @brief Returns the key of a keyboard target */
		static Keys GetTargetKey(MappingTarget target);
		/** @brief Returns the button of a gamepad button target */
		static ButtonName GetTargetButton(MappingTarget target);
		/** @brief Returns the axis of a gamepad axis target and which of its directions it is */
		static AxisName GetTargetAxis(MappingTarget target, bool& isNegative);

	private:
		static constexpr std::uint32_t GamepadMask = 0x80000000u;
		static constexpr std::uint32_t GamepadAnalogMask = 0x40000000u;
		static constexpr std::uint32_t GamepadNegativeMask = 0x20000000u;
		static constexpr std::uint32_t GamepadIndexMask = 0x0FFF0000u;
		static constexpr std::uint32_t ButtonMask = 0x0000FFFFu;
		static constexpr float GamepadDeadZone = 0.1f;

		static ControlSchemeMapping _mappings[MaxSupportedPlayers * (std::int32_t)PlayerAction::Count];
	};
}