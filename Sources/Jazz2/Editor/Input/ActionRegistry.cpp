#include "ActionRegistry.h"
#include "ActionIds.h"

#if defined(WITH_EDITOR)

#include "../../../Main.h"
#include "../../Utils/JsonFile.h"

#include <Containers/StringConcatenable.h>
#include <Core/Json/JsonDocument.h>
#include <Core/Json/JsonValue.h>
#include <IO/FileSystem.h>

#include <memory>

using namespace Death::Containers::Literals;
using namespace Death::IO;
using namespace Death::Json;

namespace Jazz2::Editor
{
	namespace
	{
		StringView GetKeyName(Keys key)
		{
			// The side buttons of a mouse are past all keys, they're not in the switch
			if (key == Shortcut::Mouse4) {
				return "Mouse 4"_s;
			} else if (key == Shortcut::Mouse5) {
				return "Mouse 5"_s;
			}
			switch (key) {
				case Keys::A: return "A"_s; case Keys::B: return "B"_s; case Keys::C: return "C"_s; case Keys::D: return "D"_s;
				case Keys::E: return "E"_s; case Keys::F: return "F"_s; case Keys::G: return "G"_s; case Keys::H: return "H"_s;
				case Keys::I: return "I"_s; case Keys::J: return "J"_s; case Keys::K: return "K"_s; case Keys::L: return "L"_s;
				case Keys::M: return "M"_s; case Keys::N: return "N"_s; case Keys::O: return "O"_s; case Keys::P: return "P"_s;
				case Keys::Q: return "Q"_s; case Keys::R: return "R"_s; case Keys::S: return "S"_s; case Keys::T: return "T"_s;
				case Keys::U: return "U"_s; case Keys::V: return "V"_s; case Keys::W: return "W"_s; case Keys::X: return "X"_s;
				case Keys::Y: return "Y"_s; case Keys::Z: return "Z"_s;
				case Keys::D0: return "0"_s; case Keys::D1: return "1"_s; case Keys::D2: return "2"_s; case Keys::D3: return "3"_s;
				case Keys::D4: return "4"_s; case Keys::D5: return "5"_s; case Keys::D6: return "6"_s; case Keys::D7: return "7"_s;
				case Keys::D8: return "8"_s; case Keys::D9: return "9"_s;
				// The keys of the numeric keypad are keys of their own, they can be given to other actions than the digits
				case Keys::NumPad0: return "Num 0"_s; case Keys::NumPad1: return "Num 1"_s; case Keys::NumPad2: return "Num 2"_s;
				case Keys::NumPad3: return "Num 3"_s; case Keys::NumPad4: return "Num 4"_s; case Keys::NumPad5: return "Num 5"_s;
				case Keys::NumPad6: return "Num 6"_s; case Keys::NumPad7: return "Num 7"_s; case Keys::NumPad8: return "Num 8"_s;
				case Keys::NumPad9: return "Num 9"_s;
				case Keys::NumPadPeriod: return "Num ."_s; case Keys::NumPadDivide: return "Num /"_s; case Keys::NumPadMultiply: return "Num *"_s;
				case Keys::F1: return "F1"_s; case Keys::F2: return "F2"_s; case Keys::F3: return "F3"_s; case Keys::F4: return "F4"_s;
				case Keys::F5: return "F5"_s; case Keys::F6: return "F6"_s; case Keys::F7: return "F7"_s; case Keys::F8: return "F8"_s;
				case Keys::F9: return "F9"_s; case Keys::F10: return "F10"_s; case Keys::F11: return "F11"_s; case Keys::F12: return "F12"_s;
				case Keys::Delete: return "Del"_s;
				case Keys::Backspace: return "Backspace"_s;
				case Keys::Return: case Keys::NumPadEnter: return "Enter"_s;
				case Keys::Escape: return "Esc"_s;
				case Keys::Space: return "Space"_s;
				case Keys::Tab: return "Tab"_s;
				case Keys::Home: return "Home"_s;
				case Keys::End: return "End"_s;
				case Keys::PageUp: return "PgUp"_s;
				case Keys::PageDown: return "PgDn"_s;
				case Keys::Plus: case Keys::NumPadPlus: case Keys::Equals: return "+"_s;
				case Keys::Minus: case Keys::NumPadMinus: return "-"_s;
				// The comma picks the tile under the pointer in the Multi-Layer Level Editor
				case Keys::Comma: return ","_s;
				case Keys::Period: return "."_s;
				case Keys::Left: return "Left"_s;
				case Keys::Right: return "Right"_s;
				case Keys::Up: return "Up"_s;
				case Keys::Down: return "Down"_s;
				default: return {};
			}
		}

		// Plus, minus and Enter of the numeric keypad are the same keys for a shortcut as the others, there's a shortcut
		// of only one of each; its digits are keys of their own, each of them can be given to an action, see GetKeyName()
		bool AreSameKey(Keys a, Keys b)
		{
			auto normalize = [](Keys key) {
				switch (key) {
					case Keys::Equals: case Keys::NumPadPlus: return Keys::Plus;
					case Keys::NumPadMinus: return Keys::Minus;
					case Keys::NumPadEnter: return Keys::Return;
					default: return key;
				}
			};
			return (normalize(a) == normalize(b));
		}
	}

	Shortcut Shortcut::FromEvent(const KeyboardEvent& event)
	{
		Shortcut shortcut;
		shortcut.Key = event.Sym;
		if ((event.Mod & KeyMod::Ctrl) != 0) {
			shortcut.Modifiers |= KeyMod::Ctrl;
		}
#if defined(DEATH_TARGET_APPLE)
		// Cmd is what Ctrl is elsewhere
		if ((event.Mod & KeyMod::Super) != 0) {
			shortcut.Modifiers |= KeyMod::Ctrl;
		}
#endif
		if ((event.Mod & KeyMod::Shift) != 0) {
			shortcut.Modifiers |= KeyMod::Shift;
		}
		if ((event.Mod & KeyMod::Alt) != 0) {
			shortcut.Modifiers |= KeyMod::Alt;
		}
		return shortcut;
	}

	Keys Shortcut::GetMouseButtonKey(MouseButton button)
	{
		switch (button) {
			case MouseButton::Fourth: return Mouse4;
			case MouseButton::Fifth: return Mouse5;
			default: return Keys::Unknown;
		}
	}

	bool Shortcut::Parse(StringView text, Shortcut& result)
	{
		struct Prefix { StringView Text; std::int32_t Modifier; };
		static const Prefix Prefixes[] = {
			{ "Ctrl+"_s, KeyMod::Ctrl }, { "Cmd+"_s, KeyMod::Ctrl }, { "Shift+"_s, KeyMod::Shift }, { "Alt+"_s, KeyMod::Alt }
		};

		// Small and capital letters are the same, "ctrl+s" is typed into a search too
		auto equalsIgnoreCase = [](StringView a, StringView b) {
			if (a.size() != b.size()) {
				return false;
			}
			for (std::size_t i = 0; i < a.size(); i++) {
				char ca = (a[i] >= 'A' && a[i] <= 'Z' ? char(a[i] - 'A' + 'a') : a[i]);
				char cb = (b[i] >= 'A' && b[i] <= 'Z' ? char(b[i] - 'A' + 'a') : b[i]);
				if (ca != cb) {
					return false;
				}
			}
			return true;
		};

		std::int32_t modifiers = 0;
		StringView rest = text.trimmed();
		bool found = true;
		while (found) {
			found = false;
			for (const Prefix& prefix : Prefixes) {
				// "Ctrl++" is Ctrl with the plus key, a prefix is only taken while something is left after it
				if (rest.size() > prefix.Text.size() && equalsIgnoreCase(rest.prefix(prefix.Text.size()), prefix.Text)) {
					modifiers |= prefix.Modifier;
					rest = rest.exceptPrefix(prefix.Text.size());
					found = true;
					break;
				}
			}
		}
		if (rest.empty()) {
			return false;
		}
		for (std::int32_t i = 0; i < std::int32_t(Keys::Count); i++) {
			if (equalsIgnoreCase(GetKeyName(Keys(i)), rest)) {
				result.Key = Keys(i);
				result.Modifiers = modifiers;
				return true;
			}
		}
		for (Keys key : { Mouse4, Mouse5 }) {
			if (equalsIgnoreCase(GetKeyName(key), rest)) {
				result.Key = key;
				result.Modifiers = modifiers;
				return true;
			}
		}
		return false;
	}

	bool Shortcut::Matches(const KeyboardEvent& event) const
	{
		if (Key == Keys::Unknown || !AreSameKey(Key, event.Sym)) {
			return false;
		}
#if !defined(DEATH_TARGET_APPLE)
		// A key pressed with the system key is meant for the system, Win+S isn't S
		if ((event.Mod & KeyMod::Super) != 0) {
			return false;
		}
#endif
		return (FromEvent(event).Modifiers == Modifiers);
	}

	bool Shortcut::IsSameAs(const Shortcut& other) const
	{
		if (Key == Keys::Unknown || other.Key == Keys::Unknown) {
			return (Key == other.Key);
		}
		return (AreSameKey(Key, other.Key) && Modifiers == other.Modifiers);
	}

	String Shortcut::ToString() const
	{
		StringView name = GetKeyName(Key);
		if (name.empty()) {
			return {};
		}
		String result;
		if ((Modifiers & KeyMod::Ctrl) != 0) {
#if defined(DEATH_TARGET_APPLE)
			result += "Cmd+"_s;
#else
			result += "Ctrl+"_s;
#endif
		}
		if ((Modifiers & KeyMod::Shift) != 0) {
			result += "Shift+"_s;
		}
		if ((Modifiers & KeyMod::Alt) != 0) {
			result += "Alt+"_s;
		}
		result += name;
		return result;
	}

	bool EditorAction::CanExecute()
	{
		return (Execute && (!IsEnabled || IsEnabled()));
	}

	String EditorAction::GetTooltip() const
	{
		String shortcut = Key.ToString();
		return (shortcut.empty() ? Label : String(Label + " ("_s + shortcut + ")"_s));
	}

	EditorAction& ActionRegistry::Add(StringView id, StringView label, EditorIcon icon, Function<void()>&& execute)
	{
		auto& action = _actions.emplace_back(std::make_unique<EditorAction>());
		action->Id = id;
		action->Label = label;
		action->Icon = icon;
		action->Execute = Death::move(execute);
		return *action;
	}

	EditorAction* ActionRegistry::Find(StringView id)
	{
		for (auto& action : _actions) {
			if (action->Id == id) {
				return action.get();
			}
		}
#if !defined(WITH_MULTIPLAYER)
		// The menus ask for the game modes and the reachability without multiplayer too, they're just left out then
		if (id.hasPrefix(ActionIds::PlayPlayersPrefix)) {
			return nullptr;
		} else if (id.hasPrefix("play."_s)) {
			static const char* const GameModeIds[] = {
				ActionIds::PlayAlone, ActionIds::PlayCooperation, ActionIds::PlayBattle, ActionIds::PlayTeamBattle, ActionIds::PlayRace,
				ActionIds::PlayTeamRace, ActionIds::PlayTreasureHunt, ActionIds::PlayTeamTreasureHunt, ActionIds::PlayCaptureTheFlag,
				ActionIds::PlayRoastTag, ActionIds::PlayLastRabbitStanding, ActionIds::PlayExtendedLastRabbitStanding, ActionIds::PlayPestilence,
				ActionIds::PlayTeamLastRabbitStanding, ActionIds::PlayJailbreak, ActionIds::PlayDeathCaptureTheFlag, ActionIds::PlayFlagRun,
				ActionIds::PlayDomination, ActionIds::PlayHeadHunters
			};
			for (const char* modeId : GameModeIds) {
				if (id == modeId) {
					return nullptr;
				}
			}
		} else if (id.hasPrefix("view.reach"_s)) {
			return nullptr;
		}
#endif
#if !defined(WITH_ANGELSCRIPT)
		// Overridden assets come only from the script of the level
		if (id == "view.overriddenAssets"_s) {
			return nullptr;
		}
#endif
		// A typo in an identifier would only leave a menu item or a button out, so it's said once
		for (const String& missing : _missingIds) {
			if (missing == id) {
				return nullptr;
			}
		}
		_missingIds.emplace_back(id);
		LOGW("Editor action \"{}\" doesn't exist", id);
		return nullptr;
	}

	bool ActionRegistry::Execute(StringView id)
	{
		EditorAction* action = Find(id);
		if (action == nullptr || !action->CanExecute()) {
			return false;
		}
		action->Execute();
		return true;
	}

	EditorAction* ActionRegistry::FindByShortcut(const Shortcut& shortcut, const EditorAction* except)
	{
		if (shortcut.Key == Keys::Unknown) {
			return nullptr;
		}
		for (auto& action : _actions) {
			if (action.get() == except || (except != nullptr && !ScopesOverlap(action->Scope, except->Scope))) {
				continue;
			}
			if (action->Key.IsSameAs(shortcut) || action->AlternateKey.IsSameAs(shortcut)) {
				return action.get();
			}
		}
		return nullptr;
	}

	bool ActionRegistry::HasConflict(const EditorAction& action) const
	{
		for (const auto& other : _actions) {
			// The key of an action of the game and one of the editor are never pressed for both
			if (other.get() == &action || !ScopesOverlap(other->Scope, action.Scope)) {
				continue;
			}
			for (const Shortcut* shortcut : { &action.Key, &action.AlternateKey }) {
				if (shortcut->Key != Keys::Unknown && (other->Key.IsSameAs(*shortcut) || other->AlternateKey.IsSameAs(*shortcut))) {
					return true;
				}
			}
		}
		return false;
	}

	void ActionRegistry::CaptureDefaults()
	{
		for (auto& action : _actions) {
			action->DefaultKey = action->Key;
			action->DefaultAlternateKey = action->AlternateKey;
		}
	}

	void ActionRegistry::ResetToDefaults()
	{
		for (auto& action : _actions) {
			action->Key = action->DefaultKey;
			action->AlternateKey = action->DefaultAlternateKey;
		}
	}

	namespace
	{
		// Reads a shortcut as the file has it: text, null for none, or the [key, modifiers] numbers of older versions,
		// returns false if it can't be read
		bool ReadShortcut(JsonElement value, Shortcut& result)
		{
			if (value.IsNull()) {
				result = Shortcut();
				return true;
			}
			if (value.IsString()) {
				return Shortcut::Parse(value.AsString(), result);
			}
			if (value.IsArray() && value.Size() == 2) {
				// The number of a key changes when a key is added to the list, it's only taken if it still has a name
				std::int32_t key = value[0].AsInt32(-1);
				std::int32_t modifiers = value[1].AsInt32(-1);
				if (key < 0 || key >= std::int32_t(Keys::Count) || modifiers < 0 || GetKeyName(Keys(key)).empty()) {
					return false;
				}
				result.Key = Keys(key);
				result.Modifiers = modifiers & (KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt);
				return true;
			}
			return false;
		}

		JsonValue WriteShortcut(const Shortcut& shortcut)
		{
			String text = shortcut.ToString();
			if (shortcut.Key == Keys::Unknown || text.empty()) {
				return nullptr;
			}
			return text;
		}
	}

	bool ActionRegistry::LoadOverrides(StringView path)
	{
		JsonDocument doc;
		if (Utils::JsonFile::Read(path, doc, 1024 * 1024, "Editor shortcuts"_s) != Utils::JsonFile::ReadResult::Ok) {
			return false;
		}
		for (auto& action : _actions) {
			JsonElement value = doc[action->Id];
			if (!value.Exists()) {
				continue;
			}
			if (value.IsObject()) {
				// Both shortcuts, each may be missing, it keeps its default then
				JsonElement key = value["Key"_s];
				if (key.Exists()) {
					Shortcut shortcut;
					if (ReadShortcut(key, shortcut)) {
						action->Key = shortcut;
					} else {
						LOGW("Editor shortcut of \"{}\" cannot be read", action->Id);
					}
				}
				JsonElement alternate = value["Alternate"_s];
				if (alternate.Exists()) {
					Shortcut shortcut;
					if (ReadShortcut(alternate, shortcut)) {
						action->AlternateKey = shortcut;
					} else {
						LOGW("Editor shortcut of \"{}\" cannot be read", action->Id);
					}
				}
				continue;
			}
			Shortcut shortcut;
			if (ReadShortcut(value, shortcut)) {
				action->Key = shortcut;
			} else {
				LOGW("Editor shortcut of \"{}\" cannot be read", action->Id);
			}
		}
		return true;
	}

	bool ActionRegistry::SaveOverrides(StringView path) const
	{
		return WriteKeymap(path, false);
	}

	bool ActionRegistry::ExportKeymap(StringView path) const
	{
		return WriteKeymap(path, true);
	}

	bool ActionRegistry::ImportKeymap(StringView path)
	{
		// Read into a copy first, a file that can't be read leaves the shortcuts as they were
		SmallVector<std::pair<Shortcut, Shortcut>, 0> before;
		for (const auto& action : _actions) {
			before.push_back({ action->Key, action->AlternateKey });
		}
		ResetToDefaults();
		if (!LoadOverrides(path)) {
			for (std::size_t i = 0; i < _actions.size(); i++) {
				_actions[i]->Key = before[i].first;
				_actions[i]->AlternateKey = before[i].second;
			}
			return false;
		}
		return true;
	}

	void ActionRegistry::ApplyPreset(KeymapPreset preset, SmallVectorImpl<String>* cleared)
	{
		// With Alternate the other shortcut of the action is set, the one it has stays
		struct Binding { const char* Id; Keys Key; std::int32_t Modifiers; bool Alternate; };
		// Like Jazz Creation Station: F flips a tile horizontally and I vertically. The eyedropper leaves I, Alt picks
		// with any tool anyway. The number keys choose the layers, B grabs a block and Ctrl+E / Shift+E take and place the
		// event under the pointer as they do by default.
		static const Binding JcsBindings[] = {
			{ ActionIds::StampFlipX, Keys::F, 0, false }, { ActionIds::StampFlipY, Keys::I, 0, false }, { ActionIds::ToolEyedropper, Keys::Unknown, 0, false },
		};
		// Like the Multi-Layer Level Editor, as JCS and: Ctrl+C and Ctrl+X make the selection the brush (it has no other
		// clipboard), Ctrl+V shows the events, Ctrl+R plays, Ctrl+Shift+R from the pointer, Ctrl+L and Shift+L go
		// through the layers, Ctrl+plus and minus zoom, the comma picks the tile under the pointer (with Shift its event
		// too), Backspace makes the brush an empty tile, E chooses an event for the tile under the pointer and M held shows
		// the masks. It can't turn the stamp, R stays the rectangle.
		static const Binding MlleBindings[] = {
			{ ActionIds::EditCopyToBrush, Keys::C, KeyMod::Ctrl, false }, { ActionIds::EditCutToBrush, Keys::X, KeyMod::Ctrl, false },
			{ ActionIds::ViewEvents, Keys::V, KeyMod::Ctrl, true },
			{ ActionIds::PlayResume, Keys::R, KeyMod::Ctrl, true }, { ActionIds::PlayHere, Keys::R, KeyMod::Ctrl | KeyMod::Shift, true },
			{ ActionIds::LayerPrevious, Keys::L, KeyMod::Ctrl, true }, { ActionIds::LayerNext, Keys::L, KeyMod::Shift, true },
			{ ActionIds::ViewZoomIn, Keys::Plus, KeyMod::Ctrl, true }, { ActionIds::ViewZoomOut, Keys::Minus, KeyMod::Ctrl, true },
			{ ActionIds::StampPickTile, Keys::Comma, 0, false }, { ActionIds::StampPickTileEvent, Keys::Comma, KeyMod::Shift, false },
			{ ActionIds::StampBlank, Keys::Backspace, 0, false }, { ActionIds::EventsChooseAtPointer, Keys::E, 0, false },
			{ ActionIds::ViewPeekMasks, Keys::M, 0, false },
		};

		ResetToDefaults();
		auto apply = [this, cleared](const Binding* bindings, std::size_t count) {
			for (std::size_t i = 0; i < count; i++) {
				// Not Find(), a preset may name actions a build leaves out, which isn't worth a warning
				EditorAction* action = nullptr;
				for (auto& candidate : _actions) {
					if (candidate->Id == StringView(bindings[i].Id)) {
						action = candidate.get();
						break;
					}
				}
				if (action == nullptr) {
					continue;
				}
				Shortcut shortcut;
				shortcut.Key = bindings[i].Key;
				shortcut.Modifiers = bindings[i].Modifiers;
				if (shortcut.Key != Keys::Unknown) {
					// Whatever had the key before is left without it, as when a shortcut is changed by hand
					while (EditorAction* other = FindByShortcut(shortcut, action)) {
						if (other->Key.IsSameAs(shortcut)) {
							other->Key = Shortcut();
						}
						if (other->AlternateKey.IsSameAs(shortcut)) {
							other->AlternateKey = Shortcut();
						}
						if (cleared != nullptr) {
							cleared->push_back(other->Label);
						}
					}
				}
				if (bindings[i].Alternate) {
					action->AlternateKey = shortcut;
				} else {
					action->Key = shortcut;
				}
			}
		};
		if (preset == KeymapPreset::Jcs || preset == KeymapPreset::Mlle) {
			apply(JcsBindings, sizeof(JcsBindings) / sizeof(JcsBindings[0]));
		}
		if (preset == KeymapPreset::Mlle) {
			apply(MlleBindings, sizeof(MlleBindings) / sizeof(MlleBindings[0]));
		}
	}

	bool ActionRegistry::MatchesWhileTyping(const KeyboardEvent& event) const
	{
		for (const auto& action : _actions) {
			// Nothing is typed while the level is played
			if (action->Scope == ActionScope::Play) {
				continue;
			}
			if (action->WorksWhileTyping && (action->Key.Matches(event) || action->AlternateKey.Matches(event))) {
				return true;
			}
		}
		return false;
	}

	bool ActionRegistry::WriteKeymap(StringView path, bool all) const
	{
		JsonValue doc = JsonValue::MakeObject();
		for (const auto& action : _actions) {
			bool keyChanged = !(action->Key.Key == action->DefaultKey.Key && action->Key.Modifiers == action->DefaultKey.Modifiers);
			bool alternateChanged = !(action->AlternateKey.Key == action->DefaultAlternateKey.Key && action->AlternateKey.Modifiers == action->DefaultAlternateKey.Modifiers);
			if (all) {
				// Every shortcut, the file stands on its own, a key without a name keeps the default where it's read
				JsonValue both = JsonValue::MakeObject();
				if (action->Key.Key == Keys::Unknown || !action->Key.ToString().empty()) {
					both.Set("Key"_s, WriteShortcut(action->Key));
				}
				if (action->AlternateKey.Key == Keys::Unknown || !action->AlternateKey.ToString().empty()) {
					both.Set("Alternate"_s, WriteShortcut(action->AlternateKey));
				}
				doc.Set(action->Id, Death::move(both));
				continue;
			}
			if (!keyChanged && !alternateChanged) {
				continue;
			}
			if (!alternateChanged) {
				doc.Set(action->Id, WriteShortcut(action->Key));
			} else {
				// Only what changed, the rest keeps its default, which may be a key without a name
				JsonValue both = JsonValue::MakeObject();
				if (keyChanged) {
					both.Set("Key"_s, WriteShortcut(action->Key));
				}
				both.Set("Alternate"_s, WriteShortcut(action->AlternateKey));
				doc.Set(action->Id, Death::move(both));
			}
		}
		// A shortcut that was removed is written as null
		if (!Utils::JsonFile::Write(path, doc)) {
			return false;
		}
#if defined(DEATH_TARGET_EMSCRIPTEN)
		fs::SyncToPersistent();
#endif
		return true;
	}

	bool ActionRegistry::HandleKey(const KeyboardEvent& event, ActionScope scope, bool repeat, EditorAction** ran)
	{
		if (ran != nullptr) {
			*ran = nullptr;
		}
		for (auto& action : _actions) {
			if (!ScopesOverlap(action->Scope, scope)) {
				continue;
			}
			if (action->Key.Matches(event) || action->AlternateKey.Matches(event)) {
				if ((!repeat || !action->IgnoresRepeat) && action->CanExecute()) {
					action->Execute();
					if (ran != nullptr) {
						*ran = action.get();
					}
				}
				return true;
			}
		}
		return false;
	}
}

#endif
