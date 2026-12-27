#include "EditorSettings.h"

#if defined(WITH_EDITOR)

#include "../../Utils/JsonFile.h"
#include "../../PreferencesCache.h"

#include <Containers/StringConcatenable.h>
#include <Core/Json/JsonDocument.h>
#include <Core/Json/JsonValue.h>
#include <IO/FileSystem.h>

#include <algorithm>
#include <memory>

using namespace Death::Containers::Literals;
using namespace Death::IO;
using namespace Death::Json;

namespace Jazz2::Editor
{
	namespace
	{
		// The file can be edited by hand, so no value is trusted to have the expected type
		void ReadPlacement(JsonElement value, EditorSettings::PanelPlacement& placement)
		{
			if (!value.IsObject()) {
				return;
			}
			placement.Floating = value.GetBool("Floating"_s, false);
			placement.X = std::clamp<float>(value.GetFloat("X"_s, 0.0f), -10000.0f, 10000.0f);
			placement.Y = std::clamp<float>(value.GetFloat("Y"_s, 0.0f), -10000.0f, 10000.0f);
			placement.Width = std::clamp<float>(value.GetFloat("Width"_s, 0.0f), 0.0f, 4000.0f);
			placement.Height = std::clamp<float>(value.GetFloat("Height"_s, 0.0f), 0.0f, 4000.0f);
			placement.Detached = value.GetBool("Detached"_s, false);
		}

		JsonValue WritePlacement(const EditorSettings::PanelPlacement& placement)
		{
			JsonValue value = JsonValue::MakeObject();
			value.Set("Floating"_s, placement.Floating);
			value.Set("X"_s, placement.X);
			value.Set("Y"_s, placement.Y);
			value.Set("Width"_s, placement.Width);
			value.Set("Height"_s, placement.Height);
			value.Set("Detached"_s, placement.Detached);
			return value;
		}

		// A list of small numbers, those out of range or twice are left out
		void ReadNumbers(JsonElement value, SmallVectorImpl<std::uint16_t>& numbers, std::int32_t maxCount)
		{
			numbers.clear();
			if (!value.IsArray()) {
				return;
			}
			for (JsonElement item : value.GetElements()) {
				std::int32_t number = item.AsInt32(-1);
				if (number >= 0 && number <= UINT16_MAX && std::int32_t(numbers.size()) < maxCount &&
					std::find(numbers.begin(), numbers.end(), std::uint16_t(number)) == numbers.end()) {
					numbers.push_back(std::uint16_t(number));
				}
			}
		}

		JsonValue WriteNumbers(const SmallVectorImpl<std::uint16_t>& numbers)
		{
			JsonValue value = JsonValue::MakeArray();
			for (std::uint16_t number : numbers) {
				value.Append(number);
			}
			return value;
		}

		// Moves a number to the front, the oldest ones are dropped
		void PushRecent(SmallVectorImpl<std::uint16_t>& numbers, std::uint16_t number, std::int32_t maxCount)
		{
			auto it = std::find(numbers.begin(), numbers.end(), number);
			if (it != numbers.end()) {
				numbers.erase(it);
			}
			numbers.insert(numbers.begin(), number);
			if (std::int32_t(numbers.size()) > maxCount) {
				numbers.truncate(std::size_t(maxCount));
			}
		}
	}

	void EditorSettings::Load()
	{
		JsonDocument document;
		if (Utils::JsonFile::Read(GetPath(), document, 1024 * 1024, "Editor settings"_s) != Utils::JsonFile::ReadResult::Ok) {
			return;
		}
		JsonElement doc = document;

		UiScale = std::clamp<float>(doc.GetFloat("UiScale"_s, 0.0f), 0.0f, 8.0f);
		ShowGrid = doc.GetBool("ShowGrid"_s, true);
		PauseLayerMovement = doc.GetBool("PauseLayerMovement"_s, false);
		EventsOnTop = doc.GetBool("EventsOnTop"_s, false);
		PreviewTexturedLayers = doc.GetBool("PreviewTexturedLayers"_s, false);
		OverriddenAssets = doc.GetBool("OverriddenAssets"_s, true);
		Tool = std::clamp<std::int32_t>(doc.GetInt32("Tool"_s, 5), 0, 255);
		PickerEvents = doc.GetBool("PickerEvents"_s, false);
		// The original tile sets have 10 tiles in a row, the key was renamed when the default became 10
		TilePickerColumns = std::clamp<std::int32_t>(doc.GetInt32("TileColumns"_s, 10), 1, 32);
		RightPanelWidth = std::clamp<float>(doc.GetFloat("RightPanelWidth"_s, 165.0f), 80.0f, 600.0f);
		LayerListHeight = std::clamp<float>(doc.GetFloat("LayerListHeight"_s, 96.0f), 32.0f, 600.0f);
		PickerPanelWidth = std::clamp<float>(doc.GetFloat("PickerPanelWidth"_s, 180.0f), 80.0f, 800.0f);
		Layout = std::clamp<std::int32_t>(doc.GetInt32("Layout"_s, 0), 0, 2);
		Expert = doc.GetBool("Expert"_s, true);
		ReadPlacement(doc["PickerPanelPlacement"_s], PickerPanelPlacement);
		ReadPlacement(doc["RightPanelPlacement"_s], RightPanelPlacement);
		PlayCharacter = std::clamp<std::int32_t>(doc.GetInt32("PlayCharacter"_s, 1), 1, 3);
		PlayDifficulty = std::clamp<std::int32_t>(doc.GetInt32("PlayDifficulty"_s, 2), 1, 3);
		PlayGameMode = std::clamp<std::int32_t>(doc.GetInt32("PlayGameMode"_s, 0), 0, 255);
		PlayPlayerCount = std::clamp<std::int32_t>(doc.GetInt32("PlayPlayerCount"_s, 2), 1, 4);
		Theme = std::clamp<std::int32_t>(doc.GetInt32("Theme"_s, 0), 0, 1);
		ReducedMotion = doc.GetBool("ReducedMotion"_s, false);
		ReadableFont = doc.GetBool("ReadableFont"_s, true);
		ScriptEditor = doc.GetString("ScriptEditor"_s);
		{
			JsonElement tools = doc["Tools"_s];
			Tools.AcrossSeams = tools.GetBool("AcrossSeams"_s, true);
			Tools.IgnoreFlips = tools.GetBool("IgnoreFlips"_s, false);
			Tools.OnlyEmpty = tools.GetBool("OnlyEmpty"_s, false);
			Tools.WandGlobal = tools.GetBool("WandGlobal"_s, false);
			Tools.Shape = std::clamp<std::int32_t>(tools.GetInt32("Shape"_s, 0), 0, 3);
			Tools.EventMode = std::clamp<std::int32_t>(tools.GetInt32("EventMode"_s, 0), 0, 3);
			Tools.MeasureArcs = std::clamp<std::int32_t>(tools.GetInt32("MeasureArcs"_s, 0x07), 0, 0xFF);
			Tools.MeasureCollisions = tools.GetBool("MeasureCollisions"_s, true);
			Tools.MirrorSwapTeams = tools.GetBool("MirrorSwapTeams"_s, false);
		}
		{
			JsonElement playTest = doc["PlayTest"_s];
			PlayTest.TimeScale = std::clamp<float>(playTest.GetFloat("TimeScale"_s, 1.0f), 0.05f, 4.0f);
			PlayTest.ShowHitboxes = playTest.GetBool("ShowHitboxes"_s, false);
			PlayTest.ShowEventZones = playTest.GetBool("ShowEventZones"_s, false);
			PlayTest.ShowDeaths = playTest.GetBool("ShowDeaths"_s, false);
			PlayTest.ReachCharacter = std::clamp<std::int32_t>(playTest.GetInt32("ReachCharacter"_s, 0), 0, 3);
			PlayTest.ReachFromMpStarts = playTest.GetBool("ReachFromMpStarts"_s, false);
		}
		ShowScreenFrame = doc.GetBool("ShowScreenFrame"_s, false);
		ScreenFrameKind = std::clamp<std::int32_t>(doc.GetInt32("ScreenFrameKind"_s, 0), 0, 3);
		CheckLevelFilter = std::clamp<std::int32_t>(doc.GetInt32("CheckLevelFilter"_s, 7), 0, 7);
		ReadNumbers(doc["RecentEvents"_s], RecentEvents, MaxRecentItems);
		ReadNumbers(doc["FavoriteEvents"_s], FavoriteEvents, MaxFavoriteItems);
		TileFavorites.clear();
		for (auto [name, item] : doc["TileFavorites"_s].GetMembers()) {
			if (!item.IsObject()) {
				continue;
			}
			TileSetFavorites& favorites = TileFavorites.emplace_back();
			favorites.TileSet = name;
			ReadNumbers(item["Recent"_s], favorites.Recent, MaxRecentItems);
			ReadNumbers(item["Favorites"_s], favorites.Favorites, MaxFavoriteItems);
		}
		RecentFiles.clear();
		for (JsonElement item : doc["RecentFiles"_s].GetElements()) {
			StringView path = item.AsString();
			if (!path.empty() && std::int32_t(RecentFiles.size()) < MaxRecentFiles) {
				RecentFiles.push_back(path);
			}
		}
	}

	bool EditorSettings::Save() const
	{
		JsonValue doc = JsonValue::MakeObject();
		doc.Set("UiScale"_s, UiScale);
		doc.Set("ShowGrid"_s, ShowGrid);
		doc.Set("PauseLayerMovement"_s, PauseLayerMovement);
		doc.Set("EventsOnTop"_s, EventsOnTop);
		doc.Set("PreviewTexturedLayers"_s, PreviewTexturedLayers);
		doc.Set("OverriddenAssets"_s, OverriddenAssets);
		doc.Set("Tool"_s, Tool);
		doc.Set("PickerEvents"_s, PickerEvents);
		doc.Set("TileColumns"_s, TilePickerColumns);
		doc.Set("RightPanelWidth"_s, RightPanelWidth);
		doc.Set("LayerListHeight"_s, LayerListHeight);
		doc.Set("PickerPanelWidth"_s, PickerPanelWidth);
		doc.Set("Layout"_s, Layout);
		doc.Set("Expert"_s, Expert);
		doc.Set("PickerPanelPlacement"_s, WritePlacement(PickerPanelPlacement));
		doc.Set("RightPanelPlacement"_s, WritePlacement(RightPanelPlacement));
		doc.Set("PlayCharacter"_s, PlayCharacter);
		doc.Set("PlayDifficulty"_s, PlayDifficulty);
		doc.Set("PlayGameMode"_s, PlayGameMode);
		doc.Set("PlayPlayerCount"_s, PlayPlayerCount);
		doc.Set("Theme"_s, Theme);
		doc.Set("ReducedMotion"_s, ReducedMotion);
		doc.Set("ReadableFont"_s, ReadableFont);
		// Written even when empty, so it can be found in the file, it's set only there
		doc.Set("ScriptEditor"_s, ScriptEditor);
		{
			JsonValue tools = JsonValue::MakeObject();
			tools.Set("AcrossSeams"_s, Tools.AcrossSeams);
			tools.Set("IgnoreFlips"_s, Tools.IgnoreFlips);
			tools.Set("OnlyEmpty"_s, Tools.OnlyEmpty);
			tools.Set("WandGlobal"_s, Tools.WandGlobal);
			tools.Set("Shape"_s, Tools.Shape);
			tools.Set("EventMode"_s, Tools.EventMode);
			tools.Set("MeasureArcs"_s, Tools.MeasureArcs);
			tools.Set("MeasureCollisions"_s, Tools.MeasureCollisions);
			tools.Set("MirrorSwapTeams"_s, Tools.MirrorSwapTeams);
			doc.Set("Tools"_s, Death::move(tools));
		}
		{
			JsonValue playTest = JsonValue::MakeObject();
			playTest.Set("TimeScale"_s, PlayTest.TimeScale);
			playTest.Set("ShowHitboxes"_s, PlayTest.ShowHitboxes);
			playTest.Set("ShowEventZones"_s, PlayTest.ShowEventZones);
			playTest.Set("ShowDeaths"_s, PlayTest.ShowDeaths);
			playTest.Set("ReachCharacter"_s, PlayTest.ReachCharacter);
			playTest.Set("ReachFromMpStarts"_s, PlayTest.ReachFromMpStarts);
			doc.Set("PlayTest"_s, Death::move(playTest));
		}
		doc.Set("ShowScreenFrame"_s, ShowScreenFrame);
		doc.Set("ScreenFrameKind"_s, ScreenFrameKind);
		doc.Set("CheckLevelFilter"_s, CheckLevelFilter);
		doc.Set("RecentEvents"_s, WriteNumbers(RecentEvents));
		doc.Set("FavoriteEvents"_s, WriteNumbers(FavoriteEvents));
		JsonValue tileFavorites = JsonValue::MakeObject();
		for (const TileSetFavorites& favorites : TileFavorites) {
			if (favorites.TileSet.empty() || (favorites.Recent.empty() && favorites.Favorites.empty())) {
				continue;
			}
			JsonValue item = JsonValue::MakeObject();
			item.Set("Recent"_s, WriteNumbers(favorites.Recent));
			item.Set("Favorites"_s, WriteNumbers(favorites.Favorites));
			tileFavorites.Set(favorites.TileSet, Death::move(item));
		}
		doc.Set("TileFavorites"_s, Death::move(tileFavorites));
		JsonValue recent = JsonValue::MakeArray();
		for (const String& path : RecentFiles) {
			recent.Append(path);
		}
		doc.Set("RecentFiles"_s, Death::move(recent));

		// Through a temporary file, a crash or a full disk while it's written would lose all settings otherwise
		if (!Utils::JsonFile::Write(GetPath(), doc)) {
			return false;
		}
#if defined(DEATH_TARGET_EMSCRIPTEN)
		fs::SyncToPersistent();
#endif
		return true;
	}

	void EditorSettings::AddRecentFile(StringView path)
	{
		for (std::size_t i = 0; i < RecentFiles.size(); i++) {
			if (RecentFiles[i] == path) {
				RecentFiles.erase(RecentFiles.begin() + i);
				break;
			}
		}
		RecentFiles.insert(RecentFiles.begin(), String(path));
		if (std::int32_t(RecentFiles.size()) > MaxRecentFiles) {
			RecentFiles.truncate(MaxRecentFiles);
		}
	}

	void EditorSettings::RemoveRecentFile(StringView path)
	{
		for (std::size_t i = 0; i < RecentFiles.size(); i++) {
			if (RecentFiles[i] == path) {
				RecentFiles.erase(RecentFiles.begin() + i);
				break;
			}
		}
	}

	void EditorSettings::AddRecentEvent(std::uint16_t type)
	{
		PushRecent(RecentEvents, type, MaxRecentItems);
	}

	EditorSettings::TileSetFavorites& EditorSettings::GetTileFavorites(StringView tileSet)
	{
		for (TileSetFavorites& favorites : TileFavorites) {
			if (favorites.TileSet == tileSet) {
				return favorites;
			}
		}
		TileSetFavorites& favorites = TileFavorites.emplace_back();
		favorites.TileSet = tileSet;
		return favorites;
	}

	void EditorSettings::AddRecentTile(StringView tileSet, std::uint16_t index)
	{
		if (!tileSet.empty()) {
			PushRecent(GetTileFavorites(tileSet).Recent, index, MaxRecentItems);
		}
	}

	String EditorSettings::GetPath()
	{
		return fs::CombinePath(PreferencesCache::GetDirectory(), "Jazz2.Editor.json"_s);
	}
}

#endif
