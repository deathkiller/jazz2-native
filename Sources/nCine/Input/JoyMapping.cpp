#include "JoyMapping.h"
#include "IInputManager.h"
#include "IInputEventHandler.h"
#include "../Base/Algorithms.h"
#include "../Primitives/Vector2.h"

#include <cstdlib>	// for strtoul()
#include <cstring>	// for memcpy()

#include <Containers/SmallVector.h>
#include <Containers/StaticArray.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Containers/StringView.h>
#include <IO/FileSystem.h>

#if defined(DEATH_TARGET_WINDOWS)
#	include <CommonWindows.h>
#	include <Utf8.h>
#endif

using namespace Death::Containers;
using namespace Death::Containers::Literals;
using namespace Death::IO;

namespace nCine
{
	namespace
	{
#include "JoyMappingDb.h"

#if defined(DEATH_TARGET_ANDROID)
		constexpr AxisName AndroidAxisNameMapping[] = {
			AxisName::LeftX,
			AxisName::LeftY,
			AxisName::RightX,
			AxisName::RightY,
			AxisName::LeftTrigger,
			AxisName::RightTrigger
		};

		constexpr ButtonName AndroidDpadButtonNameMapping[] = {
			ButtonName::Up,
			ButtonName::Right,
			ButtonName::Down,
			ButtonName::Left
		};
#elif defined(WITH_QT5)
		// Qt5Gamepad reports an already normalized gamepad and no device identity to match a mapping
		// against, so every gamepad gets this fixed layout. The order of both arrays is the contract with
		// Backends::Qt5JoystickState::IsButtonPressed() and axisValue().
		constexpr AxisName Qt5AxisNameMapping[] = {
			AxisName::LeftX,
			AxisName::LeftY,
			AxisName::RightX,
			AxisName::RightY,
			AxisName::LeftTrigger,
			AxisName::RightTrigger
		};

		constexpr ButtonName Qt5ButtonNameMapping[] = {
			ButtonName::LeftBumper,
			ButtonName::LeftStick,
			ButtonName::RightBumper,
			ButtonName::RightStick,
			ButtonName::A,
			ButtonName::B,
			ButtonName::Unknown,	// Center, which the engine has no name for
			ButtonName::Guide,
			ButtonName::Back,
			ButtonName::Start,
			ButtonName::X,
			ButtonName::Y
		};

		constexpr ButtonName Qt5DpadButtonNameMapping[] = {
			ButtonName::Up,
			ButtonName::Right,
			ButtonName::Down,
			ButtonName::Left
		};
#endif

		// TODO: Implement CRC
		//static uint16_t crc16(uint16_t crc, const void* data, size_t len)
		//{
		//	for (size_t i = 0; i < len; ++i) {
		//		uint8_t r = (uint8_t)crc ^ ((const uint8_t*)data)[i];
		//		uint16_t crcByte = 0;
		//		for (int j = 0; j < 8; ++j) {
		//			crcByte = ((crcByte ^ r) & 1 ? 0xA001 : 0) ^ crcByte >> 1;
		//			r >>= 1;
		//		}
		//		crc = crcByte ^ crc >> 8;
		//	}
		//	return crc;
		//}
	}

	constexpr std::uint32_t JoyMapping::MaxNameLength;

	const char* JoyMapping::AxesStrings[] = {
		"leftx",
		"lefty",
		"rightx",
		"righty",
		"lefttrigger",
		"righttrigger"
	};

	const char* JoyMapping::ButtonsStrings[] = {
		"a",
		"b",
		"x",
		"y",
		"back",
		"guide",
		"start",
		"leftstick",
		"rightstick",
		"leftshoulder",
		"rightshoulder",
		"dpup",
		"dpdown",
		"dpleft",
		"dpright",
		"misc1",
		"paddle1",
		"paddle2",
		"paddle3",
		"paddle4",
		"touchpad"
	};

	JoyMappedState JoyMapping::_nullMappedJoyState;
	SmallVector<JoyMappedState, JoyMapping::MaxNumJoysticks> JoyMapping::_mappedJoyStates(JoyMapping::MaxNumJoysticks);
	JoyMappedButtonEvent JoyMapping::_mappedButtonEvent;
	JoyMappedAxisEvent JoyMapping::_mappedAxisEvent;

	JoyMapping::MappingDescription::MappingDescription()
	{
		for (std::int32_t i = 0; i < MaxNumAxes; i++) {
			axes[i].name = AxisName::Unknown;
			axes[i].buttonNamePositive = ButtonName::Unknown;
			axes[i].buttonNameNegative = ButtonName::Unknown;
			axes[i].min = -1.0f;
			axes[i].max = 1.0f;
			axes[i].inMin = -1.0f;
			axes[i].inMax = 1.0f;
		}
		for (std::int32_t i = 0; i < MaxNumButtons; i++) {
			buttonAxes[i].name = AxisName::Unknown;
			buttonAxes[i].value = 0.0f;
		}
		for (std::int32_t i = 0; i < MaxNumButtons; i++) {
			buttons[i] = ButtonName::Unknown;
		}
		for (std::int32_t i = 0; i < MaxHatButtons; i++) {
			hats[i] = ButtonName::Unknown;
			hatAxes[i].name = AxisName::Unknown;
			hatAxes[i].value = 0.0f;
		}
	}

	JoyMapping::MappedJoystick::MappedJoystick()
		: crc(0), source(MappingSource::BuiltIn)
	{
		name[0] = '\0';
	}

	JoyMapping::JoyMapping()
		: _inputManager(nullptr), _inputEventHandler(nullptr)
	{
		for (std::int32_t i = 0; i < MaxNumJoysticks; i++) {
			_assignedMappings[i].isValid = false;
		}
	}

	void JoyMapping::Init(const IInputManager* inputManager)
	{
		DEATH_ASSERT(inputManager != nullptr);
		_inputManager = inputManager;

		// Add mappings from the database, without searching for duplicates
		const auto addBuiltInMapping = [this](const char* line, MappingSource source) {
			MappedJoystick mapping;
			const bool parsed = ParseMappingFromString(line, mapping, true);
			DEATH_DEBUG_ASSERT(parsed);

			if (parsed) {
				mapping.source = source;
				_mappings.push_back(Death::move(mapping));
			}
		};

		for (const char* line : ControllerMappingOverrides) {
			if (line != nullptr) {
				addBuiltInMapping(line, MappingSource::Override);
			}
		}
		for (const char* line : ControllerMappings) {
			addBuiltInMapping(line, MappingSource::BuiltIn);
		}

		LOGI("Added {} internal gamepad mappings for current platform", _mappings.size());

#if defined(DEATH_TARGET_WINDOWS)
		DWORD envLength = ::GetEnvironmentVariable(L"SDL_GAMECONTROLLERCONFIG", nullptr, 0);
		if (envLength > 0) {
			Array<wchar_t> envGameControllerConfig(NoInit, envLength);
			envLength = ::GetEnvironmentVariable(L"SDL_GAMECONTROLLERCONFIG", envGameControllerConfig, DWORD(envGameControllerConfig.size()));
			if (envLength > 0) {
				AddMappingsFromStringInternal(Utf8::FromUtf16(envGameControllerConfig, envLength), "SDL_GAMECONTROLLERCONFIG variable"_s);
			}
		}

#	if defined(DEATH_TRACE)
		wchar_t envAllowSteamVirtualGamepad[2] = {};
		envLength = ::GetEnvironmentVariable(L"SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD", envAllowSteamVirtualGamepad, 2);
		if (envLength == 1 && envAllowSteamVirtualGamepad[0] == L'1') {
			LOGI("Steam Input detected");
		}
#	endif
#elif !defined(DEATH_TARGET_ANDROID) && !defined(DEATH_TARGET_EMSCRIPTEN) && !defined(DEATH_TARGET_IOS) && !defined(DEATH_TARGET_SWITCH)
		StringView envGameControllerConfig = ::getenv("SDL_GAMECONTROLLERCONFIG");
		if (envGameControllerConfig != nullptr) {
			AddMappingsFromStringInternal(envGameControllerConfig, "SDL_GAMECONTROLLERCONFIG variable"_s);
		}

#	if defined(DEATH_TRACE)
		StringView envAllowSteamVirtualGamepad = ::getenv("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD");
		if (envAllowSteamVirtualGamepad == "1"_s) {
			LOGI("Steam Input detected");
		}
#	endif
#endif

		CheckConnectedJoystics();
	}

	void JoyMapping::AddMapping(MappedJoystick&& mapping)
	{
		// If the same GUID and CRC is not found, then mapping has to be added, not replaced
		const std::int32_t index = MatchMapping(mapping.guid, mapping.crc, MappingSource::All, false);
		if (index != -1 && _mappings[index].crc == mapping.crc) {
			_mappings[index] = Death::move(mapping);
		} else {
			_mappings.push_back(Death::move(mapping));
		}
	}

	bool JoyMapping::AddMappingsFromStringInternal(StringView mappingString, StringView traceSource)
	{
		std::int32_t parsedMappings = 0;

		StringView rest = mappingString;
		while (!rest.empty()) {
			auto split = rest.partition('\n');
			rest = split[2];

			MappedJoystick newMapping;
			if (ParseMappingFromString(split[0], newMapping, false)) {
				newMapping.source = MappingSource::User;
				AddMapping(Death::move(newMapping));
				parsedMappings++;
			}
		}

		if (!traceSource.empty()) {
			LOGI("Added {} gamepad mappings from {}", parsedMappings, traceSource);
		} else {
			LOGI("Added {} gamepad mappings", parsedMappings);
		}

		return (parsedMappings > 0);
	}

	bool JoyMapping::AddMappingsFromString(StringView mappingString)
	{
		bool mappingsAdded = AddMappingsFromStringInternal(mappingString, {});

		if (mappingsAdded) {
			CheckConnectedJoystics();
		}

		return mappingsAdded;
	}

	bool JoyMapping::AddMappingsFromFile(StringView path)
	{
		std::unique_ptr<Stream> fileHandle = fs::Open(path, FileAccess::Read);
		std::int64_t fileSize = fileHandle->GetSize();
		if (fileSize == 0 || fileSize > 32 * 1024 * 1024) {
			return false;
		}

		std::unique_ptr<char[]> fileBuffer = std::make_unique<char[]>(fileSize + 1);
		fileHandle->Read(fileBuffer.get(), fileSize);
		fileHandle.reset(nullptr);
		fileBuffer[fileSize] = '\0';

		bool mappingsAdded = AddMappingsFromStringInternal(fileBuffer.get(), String("file \""_s + path + "\""_s));

		fileBuffer = nullptr;

		if (mappingsAdded) {
			CheckConnectedJoystics();
		}

		return mappingsAdded;
	}

	void JoyMapping::OnJoyButtonPressed(const JoyButtonEvent& event)
	{
#if defined(NCINE_INPUT_DEBUGGING)
		LOGI("Button pressed - joyId: {}, buttonId: {}", event.JoyId, event.ButtonId);
#endif

		if (_inputEventHandler == nullptr || event.JoyId >= MaxNumJoysticks) {
			return;
		}

		const auto& mapping = _assignedMappings[event.JoyId];
		const bool mappingIsValid = (mapping.isValid && event.ButtonId >= 0 && event.ButtonId < static_cast<std::int32_t>(MappingDescription::MaxNumButtons));
		if (mappingIsValid) {
			if (mapping.desc.buttons[event.ButtonId] != ButtonName::Unknown) {
				_mappedButtonEvent.JoyId = event.JoyId;
				_mappedButtonEvent.ButtonName = mapping.desc.buttons[event.ButtonId];
				const std::int32_t buttonId = static_cast<std::int32_t>(_mappedButtonEvent.ButtonName);
#if defined(NCINE_INPUT_DEBUGGING)
				LOGI("Button press mapped as button {}", buttonId);
#endif
				_mappedJoyStates[event.JoyId]._buttons[buttonId] = true;
				_inputEventHandler->OnJoyMappedButtonPressed(_mappedButtonEvent);
			} else {
				// Check if the button is mapped as an axis (drives the half indicated by its sign)
				const auto& buttonAxis = mapping.desc.buttonAxes[event.ButtonId];
				if (buttonAxis.name != AxisName::Unknown) {
					_mappedAxisEvent.JoyId = event.JoyId;
					_mappedAxisEvent.AxisName = buttonAxis.name;
					_mappedAxisEvent.Value = buttonAxis.value;
#if defined(NCINE_INPUT_DEBUGGING)
					LOGI("Button press mapped as axis {}", buttonAxis.name);
#endif
					_mappedJoyStates[event.JoyId]._axesValues[static_cast<std::int32_t>(buttonAxis.name)] = _mappedAxisEvent.Value;
					_inputEventHandler->OnJoyMappedAxisMoved(_mappedAxisEvent);
				} else {
#if defined(NCINE_INPUT_DEBUGGING)
					LOGW("Button press has incorrect mapping");
#endif
				}
			}
		} else {
#if defined(NCINE_INPUT_DEBUGGING)
			LOGW("Button press has no mapping");
#endif
		}
	}

	void JoyMapping::OnJoyButtonReleased(const JoyButtonEvent& event)
	{
#if defined(NCINE_INPUT_DEBUGGING)
		LOGI("Button released - joyId: {}, buttonId: {}", event.JoyId, event.ButtonId);
#endif

		if (_inputEventHandler == nullptr || event.JoyId >= MaxNumJoysticks) {
			return;
		}

		const auto& mapping = _assignedMappings[event.JoyId];
		const bool mappingIsValid = (mapping.isValid && event.ButtonId >= 0 && event.ButtonId < static_cast<std::int32_t>(MappingDescription::MaxNumButtons));
		if (mappingIsValid) {
			// Standard button
			if (mapping.desc.buttons[event.ButtonId] != ButtonName::Unknown) {
				_mappedButtonEvent.JoyId = event.JoyId;
				_mappedButtonEvent.ButtonName = mapping.desc.buttons[event.ButtonId];
				const std::int32_t buttonId = static_cast<std::int32_t>(_mappedButtonEvent.ButtonName);
#if defined(NCINE_INPUT_DEBUGGING)
				LOGI("Button release mapped as button {}", buttonId);
#endif
				_mappedJoyStates[event.JoyId]._buttons[buttonId] = false;
				_inputEventHandler->OnJoyMappedButtonReleased(_mappedButtonEvent);
			} else {
				// Button mapped as axis
				const auto& buttonAxis = mapping.desc.buttonAxes[event.ButtonId];
				if (buttonAxis.name != AxisName::Unknown) {
					_mappedAxisEvent.JoyId = event.JoyId;
					_mappedAxisEvent.AxisName = buttonAxis.name;
					_mappedAxisEvent.Value = 0.0f;
#if defined(NCINE_INPUT_DEBUGGING)
					LOGI("Button release mapped as axis {}", buttonAxis.name);
#endif
					_mappedJoyStates[event.JoyId]._axesValues[static_cast<std::int32_t>(buttonAxis.name)] = _mappedAxisEvent.Value;
					_inputEventHandler->OnJoyMappedAxisMoved(_mappedAxisEvent);
				} else {
#if defined(NCINE_INPUT_DEBUGGING)
					LOGW("Button release has incorrect mapping");
#endif
				}
			}
		} else {
#if defined(NCINE_INPUT_DEBUGGING)
			LOGW("Button release has no mapping");
#endif
		}
	}

	void JoyMapping::OnJoyHatMoved(const JoyHatEvent& event)
	{
#if defined(NCINE_INPUT_DEBUGGING)
		LOGI("Hat moved - joyId: {}, hatId: {}, hatState: 0x{:.2x}", event.JoyId, event.HatId, event.HatState);
#endif

		if (_inputEventHandler == nullptr || event.JoyId >= MaxNumJoysticks) {
			return;
		}

		const auto& mapping = _assignedMappings[event.JoyId];
		// Only the first gamepad hat is mapped
		const bool mappingIsValid = (mapping.isValid && event.HatId == 0 && _mappedJoyStates[event.JoyId]._lastHatState != event.HatState);
		if (mappingIsValid) {
			_mappedButtonEvent.JoyId = event.JoyId;

			const unsigned char oldHatState = _mappedJoyStates[event.JoyId]._lastHatState;
			const unsigned char newHatState = event.HatState;

			constexpr unsigned char FirstHatValue = HatState::Up;
			constexpr unsigned char LastHatValue = HatState::Left;
			for (unsigned char hatValue = FirstHatValue; hatValue <= LastHatValue; hatValue *= 2) {
				if ((oldHatState & hatValue) != (newHatState & hatValue)) {
					std::int32_t hatIndex = HatStateToIndex(hatValue);
					_mappedButtonEvent.ButtonName = mapping.desc.hats[hatIndex];
					if (_mappedButtonEvent.ButtonName != ButtonName::Unknown) {
						const std::int32_t buttonId = static_cast<std::int32_t>(_mappedButtonEvent.ButtonName);
						if (newHatState & hatValue) {
#if defined(NCINE_INPUT_DEBUGGING)
							LOGI("Hat move mapped as button press {}", buttonId);
#endif
							_mappedJoyStates[event.JoyId]._buttons[buttonId] = true;
							_inputEventHandler->OnJoyMappedButtonPressed(_mappedButtonEvent);
						} else {
#if defined(NCINE_INPUT_DEBUGGING)
							LOGI("Hat move mapped as button release {}", buttonId);
#endif
							_mappedJoyStates[event.JoyId]._buttons[buttonId] = false;
							_inputEventHandler->OnJoyMappedButtonReleased(_mappedButtonEvent);
						}
					} else {
						// Hat direction mapped as a (half) axis (e.g., a D-pad used as a stick)
						const auto& hatAxis = mapping.desc.hatAxes[hatIndex];
						if (hatAxis.name != AxisName::Unknown) {
							_mappedAxisEvent.JoyId = event.JoyId;
							_mappedAxisEvent.AxisName = hatAxis.name;
							_mappedAxisEvent.Value = (newHatState & hatValue) ? hatAxis.value : 0.0f;
#if defined(NCINE_INPUT_DEBUGGING)
							LOGI("Hat move mapped as axis {} (value: {})", hatAxis.name, _mappedAxisEvent.Value);
#endif
							_mappedJoyStates[event.JoyId]._axesValues[static_cast<std::int32_t>(hatAxis.name)] = _mappedAxisEvent.Value;
							_inputEventHandler->OnJoyMappedAxisMoved(_mappedAxisEvent);
						}
					}
				}
			}
			_mappedJoyStates[event.JoyId]._lastHatState = event.HatState;
		} else {
#if defined(NCINE_INPUT_DEBUGGING)
			if (!mapping.isValid || event.HatId != 0) {
				LOGW("Hat move has no mapping");
			}
#endif
		}
	}

	void JoyMapping::OnJoyAxisMoved(const JoyAxisEvent& event)
	{
#if defined(NCINE_INPUT_DEBUGGING)
		LOGI("Axis moved - joyId: {}, axisId: {}, value: {}", event.JoyId, event.AxisId, event.Value);
#endif

		if (_inputEventHandler == nullptr || event.JoyId >= MaxNumJoysticks) {
			return;
		}

		const auto& mapping = _assignedMappings[event.JoyId];
		const bool mappingIsValid = (mapping.isValid && event.AxisId >= 0 && event.AxisId < MappingDescription::MaxNumAxes);
		if (mappingIsValid) {
			const auto& axis = mapping.desc.axes[event.AxisId];

			// Standard axis
			if (axis.name != AxisName::Unknown) {
				_mappedAxisEvent.JoyId = event.JoyId;
				_mappedAxisEvent.AxisName = axis.name;
				// Clamp the raw value to the active input range (handles "+a2"/"-a2" half inputs), then
				// linearly remap that range onto the output range (handles "+rightx"/"-rightx" half outputs)
				const float inLow = (axis.inMin < axis.inMax ? axis.inMin : axis.inMax);
				const float inHigh = (axis.inMin < axis.inMax ? axis.inMax : axis.inMin);
				const float clamped = std::clamp(event.Value, inLow, inHigh);
				const float inRange = axis.inMax - axis.inMin;
				const float value = (inRange != 0.0f ? (clamped - axis.inMin) / inRange : 0.0f);
				_mappedAxisEvent.Value = axis.min + value * (axis.max - axis.min);
#if defined(NCINE_INPUT_DEBUGGING)
				LOGI("Axis move mapped as axis {} (value: {}, normalized: {}, min: {}, max: {})", axis.name, _mappedAxisEvent.Value, value, axis.min, axis.max);
#endif
				_mappedJoyStates[event.JoyId]._axesValues[static_cast<std::int32_t>(axis.name)] = _mappedAxisEvent.Value;
				_inputEventHandler->OnJoyMappedAxisMoved(_mappedAxisEvent);
			}

			// Axis mapped as button
			if (axis.buttonNamePositive != ButtonName::Unknown) {
				_mappedButtonEvent.JoyId = event.JoyId;
				_mappedButtonEvent.ButtonName = axis.buttonNamePositive;
				const std::int32_t buttonId = static_cast<std::int32_t>(_mappedButtonEvent.ButtonName);
				bool newState = (event.Value >= IInputManager::AnalogOutButtonDeadZone);
				bool prevState = _mappedJoyStates[event.JoyId]._buttons[buttonId];
				if (newState != prevState) {
					_mappedJoyStates[event.JoyId]._buttons[buttonId] = newState;
					if (newState) {
#if defined(NCINE_INPUT_DEBUGGING)
						LOGI("Axis positive move mapped as button press {}", buttonId);
#endif
						_inputEventHandler->OnJoyMappedButtonPressed(_mappedButtonEvent);
					} else {
#if defined(NCINE_INPUT_DEBUGGING)
						LOGI("Axis positive move mapped as button release {}", buttonId);
#endif
						_inputEventHandler->OnJoyMappedButtonReleased(_mappedButtonEvent);
					}
				}
			}
			if (axis.buttonNameNegative != ButtonName::Unknown) {
				_mappedButtonEvent.JoyId = event.JoyId;
				_mappedButtonEvent.ButtonName = axis.buttonNameNegative;
				const std::int32_t buttonId = static_cast<std::int32_t>(_mappedButtonEvent.ButtonName);
				bool newState = (event.Value <= -IInputManager::AnalogOutButtonDeadZone);
				bool prevState = _mappedJoyStates[event.JoyId]._buttons[buttonId];
				if (newState != prevState) {
					_mappedJoyStates[event.JoyId]._buttons[buttonId] = newState;
					if (newState) {
#if defined(NCINE_INPUT_DEBUGGING)
						LOGI("Axis negative move mapped as button press {}", buttonId);
#endif
						_inputEventHandler->OnJoyMappedButtonPressed(_mappedButtonEvent);
					} else {
#if defined(NCINE_INPUT_DEBUGGING)
						LOGI("Axis negative move mapped as button release {}", buttonId);
#endif
						_inputEventHandler->OnJoyMappedButtonReleased(_mappedButtonEvent);
					}
				}
			}

#if defined(NCINE_INPUT_DEBUGGING)
			if (_mappedAxisEvent.AxisName == AxisName::Unknown && axis.buttonNamePositive == ButtonName::Unknown) {
				LOGW("Axis move has incorrect mapping");
			}
#endif
		} else {
#if defined(NCINE_INPUT_DEBUGGING)
			LOGW("Axis move has no mapping");
#endif
		}
	}

	bool JoyMapping::OnJoyConnected(const JoyConnectionEvent& event)
	{
#if defined(NCINE_INPUT_DEBUGGING)
		LOGI("Gamepad connected - joyId: {}", event.JoyId);
#endif

		if (event.JoyId >= MaxNumJoysticks) {
			LOGW("Maximum number of gamepads reached, skipping newly connected ({})", event.JoyId);
			return false;
		}

		const char* joyName = _inputManager->GetJoyName(event.JoyId);
		const JoystickGuid joyGuid = _inputManager->GetJoyGuid(event.JoyId);

		auto& mapping = _assignedMappings[event.JoyId];
		mapping.isValid = false;
		_mappedJoyStates[event.JoyId] = JoyMappedState();

		if (joyGuid.IsValid()) {
			std::int32_t index = FindPreferredMapping(joyGuid);
			if (index == -1) {
				// The backend knows the layout its own driver reports, which the database can't tell from the GUID
				const String providedMapping = _inputManager->GetJoyMapping(event.JoyId);
				MappedJoystick provided;
				if (!providedMapping.empty() && ParseMappingFromString(providedMapping, provided, true)) {
					mapping.isValid = true;
					mapping.desc = provided.desc;
					LOGI("Gamepad mapping for \"{}\" ({}) provided by the backend: {}", joyName, event.JoyId, providedMapping);
				} else {
					index = FindMappingByGuid(joyGuid);
				}
			}
			if (index != -1) {
				mapping.isValid = true;
				mapping.desc = _mappings[index].desc;

				const std::uint8_t* g = joyGuid.data;
				LOGI("Gamepad mapping found for \"{}\" [{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}] ({}), also known as \"{}\"", joyName, g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15], event.JoyId, _mappings[index].name);
			}
		}

#if defined(DEATH_TARGET_ANDROID)
		// Never search by name on Android, it can lead to wrong mapping
		if (!mapping.isValid) {
			auto joyNameLower = StringUtils::lowercase(StringView(joyName));
			// Don't assign Android default mapping to mice (detected as gamepads)
			if (joyNameLower.contains("mouse"_s)) {
				return false;
			}

			const std::uint8_t * g = joyGuid.data;
			LOGI("Gamepad mapping not found for \"{}\" [{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}] ({}), using Android default mapping", joyName, g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15], event.JoyId);

			mapping.isValid = true;

			for (std::int32_t i = 0; i < std::int32_t(arraySize(AndroidAxisNameMapping)); i++) {
				mapping.desc.axes[i].name = AndroidAxisNameMapping[i];
				if (mapping.desc.axes[i].name == AxisName::LeftTrigger || mapping.desc.axes[i].name == AxisName::RightTrigger) {
					mapping.desc.axes[i].min = 0.0f;
				} else {
					mapping.desc.axes[i].min = -1.0f;
				}
				mapping.desc.axes[i].max = 1.0f;
				// Full physical input range (the assigned mapping is reused across reconnects, so set explicitly)
				mapping.desc.axes[i].inMin = -1.0f;
				mapping.desc.axes[i].inMax = 1.0f;
			}

			constexpr std::int32_t AndroidButtonCount = (std::int32_t)ButtonName::Misc1;
			for (std::int32_t i = 0; i < AndroidButtonCount; i++) {
				mapping.desc.buttons[i] = (ButtonName)i;
			}
			for (std::int32_t i = AndroidButtonCount; i < std::int32_t(arraySize(mapping.desc.buttons)); i++) {
				mapping.desc.buttons[i] = ButtonName::Unknown;
			}

			for (std::int32_t i = 0; i < std::int32_t(arraySize(AndroidDpadButtonNameMapping)); i++) {
				mapping.desc.hats[i] = AndroidDpadButtonNameMapping[i];
			}
		}
#elif defined(WITH_QT5)
		// Qt5Gamepad has already mapped the device, and reports neither a GUID nor a name that could be
		// matched against the database, so its fixed layout is assigned to every gamepad it reports
		if (!mapping.isValid) {
			LOGI("Gamepad mapping not found for \"{}\" ({}), using Qt5Gamepad default mapping", joyName, event.JoyId);

			mapping.isValid = true;

			for (std::int32_t i = 0; i < std::int32_t(arraySize(Qt5AxisNameMapping)); i++) {
				mapping.desc.axes[i].name = Qt5AxisNameMapping[i];
				if (mapping.desc.axes[i].name == AxisName::LeftTrigger || mapping.desc.axes[i].name == AxisName::RightTrigger) {
					mapping.desc.axes[i].min = 0.0f;
				} else {
					mapping.desc.axes[i].min = -1.0f;
				}
				mapping.desc.axes[i].max = 1.0f;
				// Full physical input range (the assigned mapping is reused across reconnects, so set explicitly)
				mapping.desc.axes[i].inMin = -1.0f;
				mapping.desc.axes[i].inMax = 1.0f;
			}

			for (std::int32_t i = 0; i < std::int32_t(arraySize(mapping.desc.buttons)); i++) {
				mapping.desc.buttons[i] = (i < std::int32_t(arraySize(Qt5ButtonNameMapping))
					? Qt5ButtonNameMapping[i] : ButtonName::Unknown);
			}

			for (std::int32_t i = 0; i < std::int32_t(arraySize(Qt5DpadButtonNameMapping)); i++) {
				mapping.desc.hats[i] = Qt5DpadButtonNameMapping[i];
			}
		}
#elif !defined(DEATH_TARGET_EMSCRIPTEN)
		if (!mapping.isValid) {
			const std::int32_t index = FindMappingByName(joyName);
			if (index != -1) {
				mapping.isValid = true;
				mapping.desc = _mappings[index].desc;

				const std::uint8_t* g = joyGuid.data;
				LOGI("Gamepad mapping found for \"{}\" [{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}] ({})", joyName, g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15], event.JoyId);
			}
		}

		if (!mapping.isValid) {
#	if defined(DEATH_TARGET_UNIX)
			// Keyboards, mice and touchpads (SynPS/2 Synaptics TouchPad), and also VMware virtual devices on Linux/BSD
			// are incorrectly recognized as joystick in some cases, don't assign XInput mapping to them
			auto joyNameLower = StringUtils::lowercase(StringView(joyName));
			if (joyNameLower.contains("keyboard"_s) || joyNameLower.contains("mouse"_s) ||
				(joyNameLower.contains("razer "_s) && joyNameLower.contains("deathadder"_s)) ||
				(joyNameLower == "synps/2 synaptics touchpad"_s) ||
				(joyNameLower == "vmware virtual usb mouse"_s)) {
				return false;
			}
#	endif
			const std::int32_t index = FindMappingByGuid(JoystickGuidType::Xinput);
			if (index != -1) {
				mapping.isValid = true;
				mapping.desc = _mappings[index].desc;

				const std::uint8_t* g = joyGuid.data;
				LOGI("Gamepad mapping not found for \"{}\" [{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}] ({}), using XInput mapping", joyName, g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15], event.JoyId);
			}

			if (!mapping.isValid) {
				const std::uint8_t* g = joyGuid.data;
				LOGI("Gamepad mapping not found for \"{}\" [{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}] ({}), please provide correct mapping in \"gamecontrollerdb.txt\" file, otherwise the joystick will not work properly", joyName, g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15], event.JoyId);
			}
		}
#endif

		return mapping.isValid;
	}

	void JoyMapping::OnJoyDisconnected(const JoyConnectionEvent& event)
	{
#if defined(NCINE_INPUT_DEBUGGING)
		LOGI("Gamepad disconnected - joyId: {}", event.JoyId);
#endif

		if (event.JoyId >= MaxNumJoysticks) {
			return;
		}

#if (defined(WITH_SDL2) || defined(WITH_SDL3))
		// Compacting the array of mapping indices
		for (std::int32_t i = event.JoyId; i < MaxNumJoysticks - 1; i++) {
			_assignedMappings[i] = _assignedMappings[i + 1];
			_mappedJoyStates[i] = _mappedJoyStates[i + 1];
		}
		_assignedMappings[MaxNumJoysticks - 1].isValid = false;
		_mappedJoyStates[MaxNumJoysticks - 1] = JoyMappedState();
#else
		_assignedMappings[event.JoyId].isValid = false;
		_mappedJoyStates[event.JoyId] = JoyMappedState();
#endif
	}

	bool JoyMapping::IsJoyMapped(std::int32_t joyId) const
	{
		return (joyId >= 0 && joyId < MaxNumJoysticks && _assignedMappings[joyId].isValid);
	}

	bool JoyMapping::HasMappedAxis(std::int32_t joyId, AxisName axis) const
	{
		if (!IsJoyMapped(joyId)) {
			return false;
		}

		const MappingDescription& desc = _assignedMappings[joyId].desc;
		// A mapping can name an axis the joystick doesn't have - the built-in one of the PSP lists a right stick
		std::int32_t numAxes = _inputManager->GetJoyAxisCount(joyId);
		if (numAxes > MappingDescription::MaxNumAxes) {
			numAxes = MappingDescription::MaxNumAxes;
		}
		for (std::int32_t i = 0; i < numAxes; i++) {
			if (desc.axes[i].name == axis) {
				return true;
			}
		}
		for (const MappingDescription::AxisSource& source : desc.buttonAxes) {
			if (source.name == axis) {
				return true;
			}
		}
		for (const MappingDescription::AxisSource& source : desc.hatAxes) {
			if (source.name == axis) {
				return true;
			}
		}
		return false;
	}

	const JoyMappedState& JoyMapping::GetMappedState(std::int32_t joyId) const
	{
		if (joyId < 0 || joyId >= MaxNumJoysticks) {
			return _nullMappedJoyState;
		} else {
			return _mappedJoyStates[joyId];
		}
	}

	void JoyMapping::DeadZoneNormalize(Vector2f& joyVector, float deadZoneValue) const
	{
		deadZoneValue = std::clamp(deadZoneValue, 0.0f, 1.0f);

		if (joyVector.Length() <= deadZoneValue) {
			joyVector = Vector2f::Zero;
		} else {
			float normalizedLength = (joyVector.Length() - deadZoneValue) / (1.0f - deadZoneValue);
			normalizedLength = std::clamp(normalizedLength, 0.0f, 1.0f);
			joyVector = joyVector.Normalize() * normalizedLength;
		}
	}

	JoystickGuid JoyMapping::CreateJoystickGuid(std::uint16_t bus, std::uint16_t vendor, std::uint16_t product, std::uint16_t version, StringView name, std::uint8_t driverSignature, std::uint8_t driverData)
	{
		JoystickGuid guid;
		std::uint16_t* guid16 = reinterpret_cast<std::uint16_t*>(guid.data);

		*guid16++ = bus;
		// TODO: Implement CRC
		//*guid16++ = crc16(0, name.data(), name.size());
		*guid16++ = 0;

		if (vendor != 0 && product != 0) {
			*guid16++ = vendor;
			*guid16++ = 0;
			*guid16++ = product;
			*guid16++ = 0;
			*guid16++ = version;
			guid.data[14] = driverSignature;
			guid.data[15] = driverData;
		} else {
			std::size_t availableSpace = sizeof(guid.data) - 4;

			if (driverSignature != 0) {
				availableSpace -= 2;
				guid.data[14] = driverSignature;
				guid.data[15] = driverData;
			}

			if (!name.empty()) {
				std::memcpy(guid16, name.data(), std::min(name.size(), availableSpace));
			}
		}
		return guid;
	}

	void JoyMapping::CheckConnectedJoystics()
	{
		if (_inputManager == nullptr) {
			return;
		}

		for (std::int32_t i = 0; i < MaxNumJoysticks; i++) {
			if (_inputManager->IsJoyPresent(i)) {
				JoyConnectionEvent event;
				event.JoyId = i;
				OnJoyConnected(event);
			}
		}
	}

	std::int32_t JoyMapping::FindMappingByGuid(const JoystickGuid& guid) const
	{
		std::int32_t index = FindPreferredMapping(guid);
		if (index == -1) {
			JoystickGuid guidWithoutCrc = guid;
			const std::uint16_t crc = ExtractCrc(guidWithoutCrc);
			index = MatchMapping(guidWithoutCrc, crc, MappingSource::All, false);
#if !defined(DEATH_TARGET_ANDROID)
			// The version is a mask of available buttons on Android and in the MFi driver
			if (index == -1 && guid.data[14] != 'm') {
				index = MatchMapping(guidWithoutCrc, crc, MappingSource::All, true);
			}
#endif
		}
		return index;
	}

	std::int32_t JoyMapping::FindPreferredMapping(const JoystickGuid& guid) const
	{
		JoystickGuid guidWithoutCrc = guid;
		const std::uint16_t crc = ExtractCrc(guidWithoutCrc);
		const std::int32_t index = MatchMapping(guidWithoutCrc, crc, MappingSource::User, false);
		return (index != -1 ? index : MatchMapping(guidWithoutCrc, crc, MappingSource::Override, false));
	}

	std::int32_t JoyMapping::MatchMapping(JoystickGuid guid, std::uint16_t crc, MappingSource sources, bool ignoreVersion) const
	{
		if (ignoreVersion) {
			// Only GUIDs with vendor and product ID contain the version
			const std::uint8_t* g = guid.data;
			if ((g[4] == 0 && g[5] == 0) || g[6] != 0 || g[7] != 0 || (g[8] == 0 && g[9] == 0) || g[10] != 0 || g[11] != 0) {
				return -1;
			}
			guid.data[12] = 0;
			guid.data[13] = 0;
		}

		std::int32_t anyNameIndex = -1;
		std::int32_t otherNameIndex = -1;

		std::int32_t size = std::int32_t(_mappings.size());
		for (std::int32_t i = 0; i < size; i++) {
			const MappedJoystick& mapping = _mappings[i];
			if ((mapping.source & sources) != mapping.source) {
				continue;
			}

			JoystickGuid mappingGuid = mapping.guid;
			if (ignoreVersion) {
				mappingGuid.data[12] = 0;
				mappingGuid.data[13] = 0;
			}
			if (!(mappingGuid == guid)) {
				continue;
			}

			if (mapping.crc == 0) {
				if (anyNameIndex == -1) {
					anyNameIndex = i;
				}
			} else if (mapping.crc == crc) {
				return i;
			} else if (crc == 0 && otherNameIndex == -1) {
				// The joystick didn't report any CRC, so it can't be ruled out
				otherNameIndex = i;
			}
		}

		return (anyNameIndex != -1 ? anyNameIndex : otherNameIndex);
	}

	std::uint16_t JoyMapping::ExtractCrc(JoystickGuid& guid)
	{
		// Only GUIDs that start with a bus type contain the CRC, the other ones are special or only a name
		const std::uint16_t bus = std::uint16_t(guid.data[0] | (guid.data[1] << 8));
		if (bus >= ' ' && bus != /*SDL_HARDWARE_BUS_VIRTUAL*/0xFF) {
			return 0;
		}

		const std::uint16_t crc = std::uint16_t(guid.data[2] | (guid.data[3] << 8));
		guid.data[2] = 0;
		guid.data[3] = 0;
		return crc;
	}

	std::int32_t JoyMapping::FindMappingByName(const char* name) const
	{
		std::int32_t index = -1;

		std::int32_t size = std::int32_t(_mappings.size());
		for (std::int32_t i = 0; i < size; i++) {
			if (strncmp(_mappings[i].name, name, MaxNameLength) == 0) {
				index = static_cast<std::int32_t>(i);
				break;
			}
		}

		return index;
	}

	bool JoyMapping::ParseMappingFromString(StringView mappingString, MappedJoystick& map, bool suppressErrors)
	{
		if (mappingString.empty() || mappingString[0] == '#') {
			return false;
		}

		auto sub = mappingString.partition(',');
		sub[0] = sub[0].trimmed();
		if (sub[0].empty()) {
			// Ignore malformed string comming from Steam Input (2024/08/13)
			if (!mappingString.hasPrefix(",platform:"_s)) {
#if !defined(DEATH_DEBUG)
				if (!suppressErrors)
#endif
				{
					LOGE("Invalid mapping string \"{}\"", mappingString);
				}
			}
			return false;
		}

		map.guid.FromString(sub[0]);
		map.crc = ExtractCrc(map.guid);

		sub = sub[2].partition(',');
		sub[0] = sub[0].trimmed();
		if (sub[0].empty()) {
#if !defined(DEATH_DEBUG)
			if (!suppressErrors)
#endif
			{
				LOGE("Invalid mapping string \"{}\"", mappingString);
			}
			return false;
		}

		copyStringFirst(map.name, sub[0]);

		StringView hint;
		while (!sub[2].empty()) {
			sub = sub[2].partition(',');

			auto keyValue = sub[0].partition(':');
			keyValue[0] = keyValue[0].trimmed();
			keyValue[2] = keyValue[2].trimmed();
			if (keyValue[0].empty()) {
#if !defined(DEATH_DEBUG)
				if (!suppressErrors)
#endif
				{
					LOGE("Invalid mapping string \"{}\"", mappingString);
				}
				return false;
			}

			if (keyValue[0] == "platform"_s) {
				// Platform name
				if (!ParsePlatformName(keyValue[2])) {
					return false;
				}
			} else if (keyValue[0] == "crc"_s) {
				if (map.crc == 0) {
					map.crc = std::uint16_t(std::strtoul(String::nullTerminatedView(keyValue[2]).data(), nullptr, 16));
				}
			} else if (keyValue[0] == "hint"_s) {
				hint = keyValue[2];
			} else if (keyValue[0] != "type"_s && keyValue[0] != "face"_s && keyValue[0] != "sdk>="_s && keyValue[0] != "sdk<="_s) {
				// Axis output; the name may be prefixed with '+'/'-' to drive only one half of the axis
				// (e.g., "+leftx"), which lets a hat or split inputs synthesize a stick
				StringView outputName = keyValue[0];
				std::int32_t outputHalf = 0;
				if (outputName[0] == '+' || outputName[0] == '-') {
					outputHalf = (outputName[0] == '+' ? 1 : -1);
					outputName = outputName.exceptPrefix(1);
				}

				const std::int32_t axisIndex = ParseAxisName(outputName);
				if (axisIndex != -1) {
					const AxisName axisName = static_cast<AxisName>(axisIndex);

					// Determine the output range this binding drives the logical axis across
					float outMin, outMax;
					if (axisName == AxisName::LeftTrigger || axisName == AxisName::RightTrigger) {
						outMin = 0.0f; outMax = 1.0f;
					} else if (outputHalf > 0) {
						outMin = 0.0f; outMax = 1.0f;
					} else if (outputHalf < 0) {
						outMin = 0.0f; outMax = -1.0f;
					} else {
						outMin = -1.0f; outMax = 1.0f;
					}

					MappingDescription::Axis axis;
					axis.name = axisName;
					const std::int32_t axisMapping = ParseAxisInput(keyValue[2], axis);
					if (axisMapping != -1 && axisMapping < MappingDescription::MaxNumAxes) {
						// Physical axis drives (a half of) the logical axis
						auto& dst = map.desc.axes[axisMapping];
						if (dst.name == axisName && outputHalf != 0) {
							// The opposite half was already bound to this physical axis, so widen to full travel
							dst.inMin = -1.0f; dst.inMax = 1.0f;
							dst.min = -1.0f; dst.max = 1.0f;
						} else {
							dst.name = axisName;
							dst.inMin = axis.inMin;
							dst.inMax = axis.inMax;
							dst.min = outMin;
							dst.max = outMax;
						}
					} else if (std::int32_t hatAxisMapping = ParseHatMapping(keyValue[2]);
							   hatAxisMapping != -1 && hatAxisMapping < MappingDescription::MaxHatButtons) {
						// Hat direction drives (a half of) the logical axis (e.g., a sideways Joy-Con's D-pad)
						map.desc.hatAxes[hatAxisMapping].name = axisName;
						map.desc.hatAxes[hatAxisMapping].value = (outputHalf < 0 ? -1.0f : 1.0f);
					} else if (std::int32_t buttonAxisMapping = ParseButtonMapping(keyValue[2]);
							   buttonAxisMapping != -1 && buttonAxisMapping < MappingDescription::MaxNumButtons) {
						// Physical button drives (a half of) the logical axis
						map.desc.buttonAxes[buttonAxisMapping].name = axisName;
						map.desc.buttonAxes[buttonAxisMapping].value = (outputHalf < 0 ? -1.0f : 1.0f);
					} else if (!keyValue[2].empty()) {
						// It's empty sometimes
#if !defined(DEATH_DEBUG)
						if (!suppressErrors)
#endif
						{
							const uint8_t* g = map.guid.data;
							LOGW("Unsupported assignment in mapping source \"{}\" in \"{}\" [{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}]", keyValue[0], map.name, g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
						}
					}
				} else {
					// Button
					const std::int32_t buttonIndex = ParseButtonName(keyValue[0]);
					if (buttonIndex != -1) {
						const std::int32_t buttonMapping = ParseButtonMapping(keyValue[2]);
						if (buttonMapping != -1 && buttonMapping < MappingDescription::MaxNumButtons) {
							map.desc.buttons[buttonMapping] = static_cast<ButtonName>(buttonIndex);
						} else {
							const std::int32_t hatMapping = ParseHatMapping(keyValue[2]);
							if (hatMapping != -1 && hatMapping < MappingDescription::MaxHatButtons) {
								map.desc.hats[hatMapping] = static_cast<ButtonName>(buttonIndex);
							} else {
								MappingDescription::Axis axis;
								const std::int32_t axisMapping = ParseAxisInput(keyValue[2], axis);
								if (axisMapping != -1 && axisMapping < MappingDescription::MaxNumAxes) {
									// The sign of the active input half decides which button edge fires
									if (axis.inMax > 0.0f) {
										map.desc.axes[axisMapping].buttonNamePositive = static_cast<ButtonName>(buttonIndex);
									} else if (axis.inMax < 0.0f) {
										map.desc.axes[axisMapping].buttonNameNegative = static_cast<ButtonName>(buttonIndex);
									} else {
#if !defined(DEATH_DEBUG)
										if (!suppressErrors)
#endif
										{
											const std::uint8_t* g = map.guid.data;
											LOGW("Unsupported axis value \"{}\" for button mapping in \"{}\" [{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}]", keyValue[2], map.name, g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
										}
									}
								} else if (!keyValue[2].empty()) { // It's empty sometimes
#if !defined(DEATH_DEBUG)
									if (!suppressErrors)
#endif
									{
										const std::uint8_t* g = map.guid.data;
										LOGW("Unsupported assignment in mapping source \"{}\" in \"{}\" [{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}]", keyValue[0], map.name, g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);

									}
								}
							}
						}
					} else {
						// Unknown key
#if !defined(DEATH_DEBUG)
						if (!suppressErrors)
#endif
						{
							const std::uint8_t* g = map.guid.data;
							LOGW("Unsupported mapping source \"{}\" in \"{}\" [{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}]", keyValue[0], map.name, g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
						}
					}
				}
			}
		}

		// Mappings by label are converted to mappings by position, the ones by position have the hint negated
		if (hint.hasPrefix("SDL_GAMECONTROLLER_USE_BUTTON_LABELS"_s)) {
			SwapButtons(map.desc, ButtonName::A, ButtonName::B);
			SwapButtons(map.desc, ButtonName::X, ButtonName::Y);
		} else if (hint.hasPrefix("SDL_GAMECONTROLLER_USE_GAMECUBE_LABELS"_s)) {
			SwapButtons(map.desc, ButtonName::B, ButtonName::X);
		}

		return true;
	}

	void JoyMapping::SwapButtons(MappingDescription& desc, ButtonName first, ButtonName second)
	{
		const auto swapButton = [first, second](ButtonName& button) {
			if (button == first) {
				button = second;
			} else if (button == second) {
				button = first;
			}
		};

		for (ButtonName& button : desc.buttons) {
			swapButton(button);
		}
		for (ButtonName& button : desc.hats) {
			swapButton(button);
		}
		for (MappingDescription::Axis& axis : desc.axes) {
			swapButton(axis.buttonNamePositive);
			swapButton(axis.buttonNameNegative);
		}
	}

	bool JoyMapping::ParsePlatformName(StringView value) const
	{
#if defined(DEATH_TARGET_EMSCRIPTEN) || defined(DEATH_TARGET_SWITCH) || defined(DEATH_TARGET_WINDOWS_RT)
		return false;
#else
#	if defined(DEATH_TARGET_WINDOWS)
		return (value == "Windows"_s);
#	elif defined(DEATH_TARGET_ANDROID)
		return (value == "Android"_s);
#	elif defined(DEATH_TARGET_IOS)
		return (value == "iOS"_s);
#	elif defined(DEATH_TARGET_APPLE)
		// SDL3 renamed the platform
		return (value == "Mac OS X"_s || value == "macOS"_s);
#	else
		return (value == "Linux"_s);
#	endif
#endif
	}

	std::int32_t JoyMapping::ParseAxisName(StringView value) const
	{
		std::int32_t axisIndex = -1;

		for (std::int32_t i = 0; i < std::int32_t(arraySize(AxesStrings)); i++) {
			if (value == AxesStrings[i]) {
				axisIndex = i;
				break;
			}
		}

		return axisIndex;
	}

	std::int32_t JoyMapping::ParseButtonName(StringView value) const
	{
		std::int32_t buttonIndex = -1;

		for (std::int32_t i = 0; i < std::int32_t(arraySize(ButtonsStrings)); i++) {
			if (value == ButtonsStrings[i]) {
				buttonIndex = i;
				break;
			}
		}

		return buttonIndex;
	}

	std::int32_t JoyMapping::ParseAxisInput(StringView value, MappingDescription::Axis& axis) const
	{
		std::int32_t axisMapping = -1;

		// Active input range of the physical axis. Defaults to the full travel; a '+'/'-' prefix selects
		// a single half ("+a2"/"-a2") and a trailing '~' inverts the direction ("a2~").
		axis.inMin = -1.0f;
		axis.inMax = 1.0f;

		// Accepted forms: "aN", "+aN", "-aN" and any of those with a trailing "~" (inverted)
		const bool isAxis = (value.size() >= 2 && value.size() <= 5 &&
			(value[0] == 'a' || ((value[0] == '+' || value[0] == '-') && value[1] == 'a')));
		if (isAxis) {
			const char* digits = &value[1];

			if (value[0] == '+') {
				axis.inMin = 0.0f;
				axis.inMax = 1.0f;
				digits++;
			} else if (value[0] == '-') {
				axis.inMin = 0.0f;
				axis.inMax = -1.0f;
				digits++;
			}

			axisMapping = stou32(digits, value.size() - (digits - value.begin()));

			if (value[value.size() - 1] == '~') {
				const float temp = axis.inMin;
				axis.inMin = axis.inMax;
				axis.inMax = temp;
			}
		}

		return axisMapping;
	}

	std::int32_t JoyMapping::ParseButtonMapping(StringView value) const
	{
		std::int32_t buttonMapping = -1;

		if (!value.empty() && value.size() <= 3 && value[0] == 'b') {
			buttonMapping = stou32(value.begin() + 1, value.size() - 1);
		}

		return buttonMapping;
	}

	std::int32_t JoyMapping::ParseHatMapping(StringView value) const
	{
		std::int32_t hatMapping = -1;

		std::int32_t parsedHatMapping = -1;
		if (!value.empty() && value.size() <= 4 && value[0] == 'h') {
			parsedHatMapping = stou32(value.begin() + 3, value.size() - 3);
		}

		// `h0.0` is not considered a valid mapping
		if (parsedHatMapping > 0) {
			hatMapping = HatStateToIndex(parsedHatMapping);
		}

		return hatMapping;
	}

	std::int32_t JoyMapping::HatStateToIndex(std::int32_t hatState) const
	{
		std::int32_t hatIndex;

		switch (hatState) {
			case 1: hatIndex = 0; break;
			case 2: hatIndex = 1; break;
			case 4: hatIndex = 2; break;
			case 8: hatIndex = 3; break;
			default: hatIndex = -1; break;
		}

		return hatIndex;
	}
}
