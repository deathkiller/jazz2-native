#if defined(WITH_ANGELSCRIPT)

#include "Game.h"
#include "Internal.h"
#include "../ScriptDebugger.h"

#include "../../Actors/Player.h"
#include "../../Compatibility/JJ2Strings.h"
#include "../../Formats/LevelTextsChunk.h"
#include "../../UI/HUD.h"
#include "../../UI/InGameConsole.h"

#include "../../../nCine/Application.h"
#include "../../../nCine/Input/IInputManager.h"
#include "../../../nCine/Base/Algorithms.h"

#if defined(WITH_MULTIPLAYER)
#	include "../../Multiplayer/MpLevelHandler.h"
#	include "../../Multiplayer/GameModes/DominationMode.h"
#	include "../../Actors/Multiplayer/MpPlayer.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <IO/FileSystem.h>

#include <Containers/StringConcatenable.h>

using namespace Jazz2::Tiles;

namespace Jazz2::Scripting
{
	std::int32_t LevelScriptLoader::GetDifficulty() {

		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		switch (_this->_levelHandler->_difficulty) {
			case GameDifficulty::Easy: return 0;
			default:
			case GameDifficulty::Normal: return 1;
			case GameDifficulty::Hard: return 2;
		}
	}
	std::int32_t LevelScriptLoader::SetDifficulty(std::int32_t value) {

		if (value >= 0 && value <= 2) {
			// As GetDifficulty() gives it, the difficulties of the game start after the default one
			auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			_this->_levelHandler->_difficulty = (GameDifficulty)(std::int32_t(GameDifficulty::Easy) + value);
			_this->DifficultyForNextLevel = value;
		}
		return value;
	}
	GameDifficulty LevelScriptLoader::GetNextLevelDifficulty(GameDifficulty current) const {
		if (DifficultyForNextLevel >= 0 && DifficultyForNextLevel <= 2) {
			return (GameDifficulty)(std::int32_t(GameDifficulty::Easy) + DifficultyForNextLevel);
		}
		return current;
	}
	std::uint32_t LevelScriptLoader::GetActiveGameTicks() {
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return std::uint32_t(std::max<std::int32_t>(_this->_scriptTick, 0));
	}

	String getLevelFileName() {
		// The name of the file of the level as JJ2+ has it, which scripts take layers of (jjLayersFromLevel()), not the
		// episode and the level the game knows it by
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return String(fs::GetFileName(owner->GetLevelHandler()->GetLevelName())) + ".j2l"_s;
	}
	String getCurrLevelName() {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return owner->GetLevelHandler()->GetLevelDisplayName();
	}
	void setCurrLevelName(const String& in) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		owner->GetLevelHandler()->SetLevelDisplayName(in);
	}
	String LevelScriptLoader::get_jjMusicFileName() {

		// A temporary music doesn't change it, all the names are in lower case, as in JJ2+
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return StringUtils::lowercase(GetOriginalFileName(fs::GetFileName(_this->_levelHandler->_musicDefaultPath)));
	}
	String get_jjTilesetFileName() {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		auto tileMap = owner->GetLevelHandler()->TileMap();
		if (tileMap == nullptr) {
			return "";
		}
		auto paths = tileMap->GetUsedTileSetPaths();
		return (paths.empty() ? String{} : String(StringUtils::lowercase(GetOriginalFileName(paths[0])) + ".j2t"_s));
	}

	String LevelScriptLoader::get_jjHelpStrings(std::uint32_t index) {

		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return _this->_levelHandler->GetScriptText(index);
	}
	void LevelScriptLoader::set_jjHelpStrings(std::uint32_t index, const String& text) {

		ScriptLoader::FromActiveContext<LevelScriptLoader>()->SetHelpString(index, text);
	}
	void LevelScriptLoader::SetHelpString(std::uint32_t index, const String& text)
	{
		if (index >= Formats::LevelTextsChunk::MaxTexts) {
			return;
		}
		// Read back as it is, shown in the formatting of the original game as the texts of the level
		_helpStringWrites[index] = text;
		_levelHandler->OverrideScriptText(index, text);
		String recodedText = Compatibility::JJ2Strings::RecodeString(text);
		if (IsRunningOnServerOnly()) {
			_levelHandler->OverrideLevelText(index, recodedText);
		} else {
			// The clients run it themselves
			_levelHandler->LevelHandler::OverrideLevelText(index, recodedText);
		}
	}

	std::int32_t get_gameState() {
		// A game without a multiplayer round always runs (GAME::STARTED), as in single player of JJ2+
#if defined(WITH_MULTIPLAYER)
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(owner->GetLevelHandler())) {
			using LevelState = Multiplayer::MpLevelHandler::LevelState;
			switch (mpHandler->GetLevelState()) {
				case LevelState::Running: return (mpHandler->IsOvertime() ? gameOVERTIME : gameSTARTED);
				case LevelState::Ending:
				case LevelState::Ended:
				case LevelState::Unknown:
				case LevelState::InitialUpdatePending: return gameSTOPPED;
				default: return gamePREGAME;
			}
		}
#endif
		return gameSTARTED;
	}

	Legacy::jjCONTROLPOINT* LevelScriptLoader::GetControlPoint(std::int32_t index)
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return &_this->_controlPoints[index >= 0 && index < 16 ? index : 0];
	}

	void LevelScriptLoader::UpdateGameMode()
	{
		gameMode = GM_SP;
		customMode = 0;
		isServer = false;
		partyMode = gameLOCAL;
#if defined(WITH_MULTIPLAYER)
		// The base mode and the custom mode of JJ2+ (GAME::Custom values) the mode is built on
		auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler);
		if (mpHandler == nullptr) {
			return;
		}
		// A session that others can join is an online one, the game doesn't tell a LAN apart
		isServer = mpHandler->IsServer();
		partyMode = (mpHandler->IsLocalSession() ? gameLOCAL : gameINTERNET);

		// Control points of Domination, synchronized to clients as objects of the game mode
		std::int32_t pointCount = 0;
		for (const auto& obj : mpHandler->GetGameModeObjects()) {
			if (obj.Type != Multiplayer::GameModes::GameModeObjectType::ControlPoint || pointCount >= 16) {
				continue;
			}
			auto& cp = _controlPoints[pointCount++];
			if (cp.name != obj.Name) {
				cp.name = obj.Name;
			}
			cp.xTile = (std::int32_t)(obj.Pos.X / 32.0f);
			cp.yTile = (std::int32_t)(obj.Pos.Y / 32.0f);
			cp.direction = (obj.Direction < 0 ? -1 : 1);
			cp.controlTeam = (obj.Team == Multiplayer::GameModes::GameModeObject::NeutralTeam ? -1 : (std::int32_t)obj.Team);
			cp.xPos = obj.Pos.X;
			cp.yPos = obj.Pos.Y;
		}
		if (pointCount == 0 && mpHandler->GetGameMode() == Multiplayer::MpGameMode::Domination) {
			// The round hasn't started yet, but scripts look for the points when the level is loaded. They don't move, so
			// they are looked up only once
			if (!_controlPointsFound) {
				_controlPointsFound = true;
				SmallVector<Multiplayer::GameModes::CapturePointInfo, 0> points;
				Multiplayer::GameModes::DominationMode::FindControlPoints(*mpHandler, points);
				for (const auto& point : points) {
					auto& cp = _controlPoints[pointCount++];
					cp.name = point.Name;
					cp.xTile = (std::int32_t)(point.Pos.X / 32.0f);
					cp.yTile = (std::int32_t)(point.Pos.Y / 32.0f);
					cp.direction = (point.Direction < 0 ? -1 : 1);
					cp.controlTeam = -1;
					cp.xPos = point.Pos.X;
					cp.yPos = point.Pos.Y;
				}
			} else {
				pointCount = 16;
			}
		}
		for (std::int32_t i = pointCount; i < 16; i++) {
			_controlPoints[i] = {};
		}
		const auto& serverConfig = mpHandler->GetServerConfiguration();
		maxScore = (std::int32_t)serverConfig.TotalKills;
		switch (mpHandler->GetGameMode()) {
			case Multiplayer::MpGameMode::Battle: gameMode = GM_BATTLE; break;
			case Multiplayer::MpGameMode::TeamBattle: gameMode = GM_CTF; customMode = 11; break;
			case Multiplayer::MpGameMode::Race:
			case Multiplayer::MpGameMode::TeamRace: gameMode = GM_RACE; maxScore = (std::int32_t)serverConfig.TotalLaps; break;
			case Multiplayer::MpGameMode::TreasureHunt:
			case Multiplayer::MpGameMode::TeamTreasureHunt: gameMode = GM_TREASURE; maxScore = (std::int32_t)serverConfig.TotalTreasureCollected; break;
			case Multiplayer::MpGameMode::CaptureTheFlag: gameMode = GM_CTF; break;
			case Multiplayer::MpGameMode::Cooperation: gameMode = GM_COOP; maxScore = 0; break;
			case Multiplayer::MpGameMode::RoastTag: gameMode = GM_BATTLE; customMode = 1; break;
			case Multiplayer::MpGameMode::LastRabbitStanding: gameMode = GM_BATTLE; customMode = 2; break;
			case Multiplayer::MpGameMode::ExtendedLastRabbitStanding: gameMode = GM_BATTLE; customMode = 3; break;
			case Multiplayer::MpGameMode::Pestilence: gameMode = GM_BATTLE; customMode = 4; break;
			case Multiplayer::MpGameMode::Jailbreak: gameMode = GM_CTF; customMode = 12; break;
			case Multiplayer::MpGameMode::DeathCaptureTheFlag: gameMode = GM_CTF; customMode = 13; break;
			case Multiplayer::MpGameMode::FlagRun: gameMode = GM_CTF; customMode = 14; break;
			case Multiplayer::MpGameMode::TeamLastRabbitStanding: gameMode = GM_CTF; customMode = 15; break;
			case Multiplayer::MpGameMode::Domination: gameMode = GM_CTF; customMode = 16; break;
			case Multiplayer::MpGameMode::HeadHunters: gameMode = GM_CTF; customMode = 17; break;
			default: break;
		}
#endif
	}

	// TODO

	void LevelScriptLoader::jjAlert(const String& text, bool sendToAll, std::uint32_t size)
	{
		// In the colors of a message (see Compatibility::JJ2Strings::RecodeScriptString()), a small one is written to the
		// messages at the bottom of the screen as in JJ2+, the others are shown big
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		String recodedText = Compatibility::JJ2Strings::RecodeScriptString(text, true);
		constexpr std::uint32_t SizeSmall = 1;	// STRING::SMALL
#if defined(WITH_MULTIPLAYER)
		// A server shows it to all players, itself included
		auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_this->_levelHandler);
		if (sendToAll && mpHandler != nullptr && mpHandler->IsServer()) {
			if (size == SizeSmall) {
				mpHandler->SendMessageToAll(recodedText);
			} else {
				mpHandler->ShowAlertToAllPlayers(StringView(recodedText));
			}
			return;
		}
#endif
		if (_this->_inRemoteCallback) {
			// The client of the player calls the function too
			return;
		}
		// Only the server runs an object, its text is for the player it works with
		Actors::Player* player = (_this->IsReplicatingEffects() ? _this->_standInPlayer : nullptr);
		if (size == SizeSmall && player == nullptr) {
			_this->_levelHandler->_console->WriteLine(UI::MessageLevel::Info, recodedText);
		} else {
			_this->ShowLevelText(recodedText, size, player);
		}
	}
	void LevelScriptLoader::jjPrint(const String& text, bool timestamp) {
		LOGW("{}", text);
	}
	void LevelScriptLoader::jjDebug(const String& text, bool timestamp) {
		LOGD("{}", text);
#if defined(WITH_ANGELSCRIPT_DEBUGGER)
		ScriptDebugger::Output(text);
#endif
	}
	void LevelScriptLoader::jjChat(const String& text, bool teamchat) {
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		if (text.hasPrefix('/')) {
			_this->ProcessChatCommand(text.exceptPrefix(1));
			return;
		}

#if defined(WITH_MULTIPLAYER)
		// Said by the local player in multiplayer, as typed in the chat - without telling the script of it (see OnLocalChat())
		if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_this->_levelHandler)) {
			_this->_sendingScriptChat = true;
			mpHandler->OnConsoleCommand(Compatibility::JJ2Strings::RecodeScriptString(text, true));
			_this->_sendingScriptChat = false;
			return;
		}
#endif
		// There's nobody to send it to, it's shown as a message of the player
		_this->_levelHandler->_console->WriteLine(UI::MessageLevel::Info, Compatibility::JJ2Strings::RecodeScriptString(text, true));
	}
	bool LevelScriptLoader::jjIsValidCheat(const String& text) {
		// Scripts block all cheats by it, so also those only JJ2+ or only this game has count
		static constexpr StringView OtherCheats[] = { "jjcolor"_s, "jjending"_s, "jjfire"_s, "jjinv"_s, "jjlight"_s, "jjnowall"_s, "jjq"_s };

		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		String line = StringUtils::lowercase(text);
		return (std::find(std::begin(OtherCheats), std::end(OtherCheats), line) != std::end(OtherCheats) || _this->_levelHandler->ApplyCheat(line, {}));
	}
	bool LevelScriptLoader::get_jjFriendlyFire() {
#if defined(WITH_MULTIPLAYER)
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_this->_levelHandler)) {
			return mpHandler->GetServerConfiguration().FriendlyFire;
		}
#endif
		return false;
	}
	void LevelScriptLoader::ProcessChatCommand(StringView line) {
		auto parts = line.trimmed().partition(' ');
		String command = StringUtils::lowercase(parts[0]);
		String argument(parts[2].trimmed());

#if defined(WITH_MULTIPLAYER)
		if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler)) {
			if (mpHandler->ProcessScriptCommand(command, argument)) {
				return;
			}
		}
#endif
		if (command == "trigger"_s) {
			auto args = argument.partition(' ');
			String id(args[0]);
			char* end = nullptr;
			long value = std::strtol(id.data(), &end, 10);
			if (end != id.data() && value >= 0 && value < 32) {
				set_jjTriggers(std::uint8_t(value), args[2].trimmed() != "off"_s);
			}
		} else if (command == "me"_s) {
			// What the player does, said as an ordinary message
			if (!argument.empty()) {
				jjChat(argument, false);
			}
		} else if (command == "smhealth"_s || command == "maxhealth"_s) {
			// The maximum health of the players, scripts raise it as a reward
			char* end = nullptr;
			long value = std::strtol(argument.data(), &end, 10);
			if (end != argument.data() && value >= 1 && value <= 99) {
				for (Actors::Player* player : _levelHandler->_players) {
					GetPlayerBackingStore(player)->SetMaxHealth(std::int32_t(value));
				}
			}
		} else if (command == "maxresolution"_s) {
			// Reported back by jjResolutionMaxWidth/Height, it limits a larger view but never shrinks the default one
			auto size = argument.partition('x');
			char* endW = nullptr;
			char* endH = nullptr;
			String width(size[0]);
			String height(size[2]);
			long w = std::strtol(width.data(), &endW, 10);
			long h = std::strtol(height.data(), &endH, 10);
			if (endW != width.data() && endH != height.data() && w > 0 && h > 0) {
				_maxResolution = Vector2i(std::int32_t(w), std::int32_t(h));
				checkedMaxSubVideoWidth = _maxResolution.X;
				checkedMaxSubVideoHeight = _maxResolution.Y;
				_maxResolutionPending = true;
				ApplyViewChanges(false);
			}
		} else if (command == "difficulty"_s) {
			std::int32_t value = -1;
			if (argument == "easy"_s) value = 0;
			else if (argument == "medium"_s || argument == "normal"_s) value = 1;
			else if (argument == "hard"_s) value = 2;
			// Turbo isn't a difficulty of the game, it's ignored as `jjDifficulty = 3` is
			if (value >= 0) {
				_levelHandler->_difficulty = (GameDifficulty)(std::int32_t(GameDifficulty::Easy) + value);
				DifficultyForNextLevel = value;
			}
		} else {
			// Commands of a multiplayer server (/gamemode, /mouseaim, /noctfcolors, ...), nothing to do in this game
			LOGD("Command \"/{}\" of the script ignored", line);
		}
	}
	void LevelScriptLoader::jjConsole(const String& text, bool sendToAll) {
		LOGI("{}", text);
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		String recodedText = Compatibility::JJ2Strings::RecodeScriptString(text, true);
#if defined(WITH_MULTIPLAYER)
		// A server writes it to the consoles of all players, itself included
		auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_this->_levelHandler);
		if (sendToAll && mpHandler != nullptr && mpHandler->IsServer()) {
			mpHandler->SendMessageToAll(recodedText);
			return;
		}
#endif
		_this->_levelHandler->_console->WriteLine(UI::MessageLevel::Important, recodedText);
	}
	void LevelScriptLoader::jjSpy(const String& text) {
		LOGD("{}", text);
	}

	// TODO

	std::int32_t getBorderWidth() {
		noop(); return 0;
	}
	std::int32_t getScriptModuleID() {
		return std::int32_t(ScriptLoader::FromActiveContext<LevelScriptLoader>()->GetCurrentModuleID());
	}
	std::int32_t getBorderHeight() {
		noop(); return 0;
	}
	bool getSplitscreenType() {
		return ScriptLoader::FromActiveContext<LevelScriptLoader>()->_verticalSplitscreen;
	}
	bool setSplitscreenType(bool value) {
		// Kept for the scripts, the split screen is laid out as the player prefers it
		ScriptLoader::FromActiveContext<LevelScriptLoader>()->_verticalSplitscreen = value;
		return value;
	}

	// TODO

	bool requestScreenshot(const String& filename) {
		noop(); return false;
	}

	std::int32_t get_teamScore(std::int32_t color) {
#if defined(WITH_MULTIPLAYER)
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(owner->GetLevelHandler())) {
			return (std::int32_t)mpHandler->GetSyncedTeamScore((std::uint8_t)color);
		}
#endif
		return 0;
	}
	// The player with the role in the multiplayer game mode, or nullptr
	static jjPLAYER* GetPlayerWithModeRole(std::uint8_t flag) {
#if defined(WITH_MULTIPLAYER)
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		for (auto* player : owner->GetPlayers()) {
			if (auto* mpPlayer = runtime_cast<Actors::Multiplayer::MpPlayer>(player)) {
				auto peerDesc = mpPlayer->GetPeerDescriptor();
				if (peerDesc != nullptr && (peerDesc->ModeFlags & flag) != 0) {
					return owner->GetPlayerBackingStore(player);
				}
			}
		}
		// A client knows the roles of the others too
		if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(owner->GetLevelHandler())) {
			for (std::uint32_t i = 0; i < UINT8_MAX; i++) {
				const auto* info = mpHandler->GetRemotePlayerInfo(i);
				if (info != nullptr && (info->ModeFlags & flag) != 0) {
					return owner->GetPlayerBackingStore(std::int32_t(i));
				}
			}
		}
#endif
		return nullptr;
	}
	jjPLAYER* get_tokenOwner() {
#if defined(WITH_MULTIPLAYER)
		return GetPlayerWithModeRole((std::uint8_t)Multiplayer::GameModes::PlayerModeFlags::It);
#else
		return nullptr;
#endif
	}
	jjPLAYER* get_bottomFeeder() {
#if defined(WITH_MULTIPLAYER)
		return GetPlayerWithModeRole((std::uint8_t)Multiplayer::GameModes::PlayerModeFlags::BottomFeeder);
#else
		return nullptr;
#endif
	}
	bool get_doZombiesAlreadyExist() {
#if defined(WITH_MULTIPLAYER)
		return (GetPlayerWithModeRole((std::uint8_t)Multiplayer::GameModes::PlayerModeFlags::Zombie) != nullptr);
#else
		return false;
#endif
	}

	std::int32_t GetMaxHealth() {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		auto players = owner->GetPlayers();
		return (players.size() == 0 ? 5 : players[0]->GetMaxHealth());
	}
	std::int32_t GetStartHealth() {
		// Players spawn at full health, so the starting health matches the maximum health
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		auto players = owner->GetPlayers();
		return (players.size() == 0 ? 5 : players[0]->GetMaxHealth());
	}

	bool getEnabledTeam(std::uint8_t team) {
		// The teams of a team game mode, TEAM::BLUE (0) to TEAM::YELLOW (3)
#if defined(WITH_MULTIPLAYER)
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(owner->GetLevelHandler())) {
			return (team < static_cast<Multiplayer::GameModes::IGameModeContext*>(mpHandler)->GetTeamCount());
		}
#endif
		return false;
	}

	// The key of the game a virtual-key code of Windows is, as `jjKey` takes them, `Keys::Unknown` for none
	static Keys VirtualKeyToKey(std::uint8_t key) {
		if (key >= 0x30 && key <= 0x39) {
			return Keys(std::int32_t(Keys::D0) + (key - 0x30));
		}
		if (key >= 0x41 && key <= 0x5A) {
			return Keys(std::int32_t(Keys::A) + (key - 0x41));
		}
		if (key >= 0x60 && key <= 0x69) {
			return Keys(std::int32_t(Keys::NumPad0) + (key - 0x60));
		}
		if (key >= 0x70 && key <= 0x7E) {
			return Keys(std::int32_t(Keys::F1) + (key - 0x70));
		}
		switch (key) {
			case 0x08: return Keys::Backspace;
			case 0x09: return Keys::Tab;
			case 0x0D: return Keys::Return;
			case 0x13: return Keys::Pause;
			case 0x14: return Keys::CapsLock;
			case 0x1B: return Keys::Escape;
			case 0x20: return Keys::Space;
			case 0x21: return Keys::PageUp;
			case 0x22: return Keys::PageDown;
			case 0x23: return Keys::End;
			case 0x24: return Keys::Home;
			case 0x25: return Keys::Left;
			case 0x26: return Keys::Up;
			case 0x27: return Keys::Right;
			case 0x28: return Keys::Down;
			case 0x2C: return Keys::PrintScreen;
			case 0x2D: return Keys::Insert;
			case 0x2E: return Keys::Delete;
			case 0x5B: return Keys::LSuper;
			case 0x5C: return Keys::RSuper;
			case 0x5D: return Keys::Menu;
			case 0x6A: return Keys::NumPadMultiply;
			case 0x6B: return Keys::NumPadPlus;
			case 0x6D: return Keys::NumPadMinus;
			case 0x6E: return Keys::NumPadPeriod;
			case 0x6F: return Keys::NumPadDivide;
			case 0x90: return Keys::NumLock;
			case 0x91: return Keys::ScrollLock;
			case 0xA0: return Keys::LShift;
			case 0xA1: return Keys::RShift;
			case 0xA2: return Keys::LCtrl;
			case 0xA3: return Keys::RCtrl;
			case 0xA4: return Keys::LAlt;
			case 0xA5: return Keys::RAlt;
			case 0xBA: return Keys::Semicolon;
			case 0xBB: return Keys::Plus;
			case 0xBC: return Keys::Comma;
			case 0xBD: return Keys::Minus;
			case 0xBE: return Keys::Period;
			case 0xBF: return Keys::Slash;
			case 0xC0: return Keys::Backquote;
			case 0xDB: return Keys::LeftBracket;
			case 0xDC: return Keys::Backslash;
			case 0xDD: return Keys::RightBracket;
			case 0xDE: return Keys::Quote;
			default: return Keys::Unknown;
		}
	}

	bool getKeyDown(std::uint8_t key) {
		// Virtual-key codes of Windows, as JJ2+ has them - mouse buttons, either of two sides of a modifier, or a key
		if (ScriptLoader::FromActiveContext<LevelScriptLoader>()->GetLevelHandler()->IsInputTaken()) {
			// A window of the administration is open, what is written there or clicked isn't for the scripts
			return false;
		}
		auto& input = theApplication().GetInputManager();
		switch (key) {
			case 0x01: return input.GetMouseState().IsButtonDown(MouseButton::Left);
			case 0x02: return input.GetMouseState().IsButtonDown(MouseButton::Right);
			case 0x04: return input.GetMouseState().IsButtonDown(MouseButton::Middle);
			case 0x05: return input.GetMouseState().IsButtonDown(MouseButton::Fourth);
			case 0x06: return input.GetMouseState().IsButtonDown(MouseButton::Fifth);
			case 0x10: return input.GetKeyboardState().IsKeyDown(Keys::LShift) || input.GetKeyboardState().IsKeyDown(Keys::RShift);
			case 0x11: return input.GetKeyboardState().IsKeyDown(Keys::LCtrl) || input.GetKeyboardState().IsKeyDown(Keys::RCtrl);
			case 0x12: return input.GetKeyboardState().IsKeyDown(Keys::LAlt) || input.GetKeyboardState().IsKeyDown(Keys::RAlt);
		}
		Keys mapped = VirtualKeyToKey(key);
		return (mapped != Keys::Unknown && input.GetKeyboardState().IsKeyDown(mapped));
	}

	// The position of the mouse in the view of the game, on the canvas of the HUD while a single player draws on it
	static Vector2i GetCursorInView() {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		auto& mouse = theApplication().GetInputManager().GetMouseState();
		Vector2i windowSize = theApplication().GetResolution();
		LevelHandler* levelHandler = owner->GetLevelHandler();
		Vector2i viewSize = levelHandler->GetSceneViewSize();
		if (windowSize.X <= 0 || windowSize.Y <= 0 || viewSize.X <= 0 || viewSize.Y <= 0) {
			return Vector2i(mouse.X, mouse.Y);
		}
		Vector2i pos = Vector2i(mouse.X * viewSize.X / windowSize.X, mouse.Y * viewSize.Y / windowSize.Y);
		if (owner->IsDrawingHud() && levelHandler->GetPlayers().size() == 1) {
			Vector2f origin = owner->GetHudOffset() / owner->GetHudScale();
			return pos - Vector2i(std::int32_t(origin.X), std::int32_t(origin.Y));
		}
		pos.X -= levelHandler->GetGameArea().X;
		return pos;
	}

	std::int32_t getCursorX() {
		return GetCursorInView().X;
	}
	std::int32_t getCursorY() {
		return GetCursorInView().Y;
	}

	void LevelScriptLoader::ShowLevelText(StringView text, std::uint32_t size, Actors::Player* player)
	{
#if defined(WITH_MULTIPLAYER)
		auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler);
		if (mpHandler != nullptr && player != nullptr && !IsLocalPlayer(player)) {
			// An object did it to a player of a client, which shows it - it calls the rest of the script itself
			if (IsReplicatingEffects()) {
				mpHandler->ShowAlertToPlayer(player, text);
			}
			return;
		}
#endif
		// STRING::Size of JJ2+
		constexpr std::uint32_t SizeSmall = 1;
		constexpr std::uint32_t SizeLarge = 2;

		_levelHandler->ShowLevelText(text);
		if (_levelHandler->_hud != nullptr) {
			_levelHandler->_hud->SetLevelTextScale(size == SizeSmall ? 0.8f : (size == SizeLarge ? 1.25f : 1.0f));
		}
	}

	void LevelScriptLoader::RegisterLegacyGame(asIScriptEngine* engine)
	{
		engine->SetDefaultNamespace("");
		/**
		 * @brief Returns the sine of an angle from a 1024-step table
		 *
		 * A full turn is 1024 units and larger values wrap around, so any `uint` angle is valid. The game uses the same
		 * table for rotating platforms and similar motion; the native @ref sin() may be more convenient elsewhere.
		 */
		engine->RegisterGlobalFunction("float jjSin(uint angle)", asFUNCTION(get_sinTable), asCALL_CDECL);
		/**
		 * @brief Returns the cosine of an angle from a 1024-step table
		 *
		 * A full turn is 1024 units and larger values wrap around. See also @ref jjSin().
		 */
		engine->RegisterGlobalFunction("float jjCos(uint angle)", asFUNCTION(get_cosTable), asCALL_CDECL);
		/** @brief Returns a random 32-bit number */
		engine->RegisterGlobalFunction("uint jjRandom()", asFUNCTION(RandWord32), asCALL_CDECL);
		/** @brief Returns the current UTC time as whole seconds since 1 January 1970 */
		engine->RegisterGlobalFunction("uint64 jjUnixTimeSec()", asFUNCTION(unixTimeSec), asCALL_CDECL);
		/** @brief Returns the current UTC time as milliseconds since 1 January 1970 */
		engine->RegisterGlobalFunction("uint64 jjUnixTimeMs()", asFUNCTION(unixTimeMs), asCALL_CDECL);

		/** @brief Returns whether the text is a cheat code, letter case is ignored */
		engine->RegisterGlobalFunction("bool jjIsValidCheat(const string &in text)", asFUNCTION(jjIsValidCheat), asCALL_CDECL);
		static bool debugF10 = false;
		/** @brief Whether the debug display of the original game is on, always `false` */
		engine->RegisterGlobalProperty("const bool jjDebugF10", &debugF10);

		/**
		 * @brief Checks whether a string is a valid regular expression
		 *
		 * Expressions follow the ECMAScript grammar, `^` and `$` also match at the beginning and the end of every line.
		 * Unlike the other regex functions, an invalid expression is not reported as an error here, so call this first
		 * whenever the expression comes from user input.
		 */
		engine->RegisterGlobalFunction("bool jjRegexIsValid(const string &in expression)", asFUNCTION(jjRegexIsValid), asCALL_CDECL);
		/**
		 * @brief Checks whether a regular expression matches the whole text
		 *
		 * A match of only part of the text is not enough, use @ref jjRegexSearch() for that. If `ignoreCase` is `true`,
		 * letter case is ignored. An invalid expression logs an error and returns `false`.
		 */
		engine->RegisterGlobalFunction("bool jjRegexMatch(const string &in text, const string &in expression, bool ignoreCase = false)", asFUNCTION(jjRegexMatch), asCALL_CDECL);
		/**
		 * @brief Checks whether a regular expression matches the whole text, with captured groups
		 *
		 * `results` receives the whole match first and then each captured group, or nothing if there's no match.
		 */
		engine->RegisterGlobalFunction("bool jjRegexMatch(const string &in text, const string &in expression, array<string> &out results, bool ignoreCase = false)", asFUNCTION(jjRegexMatchWithResults), asCALL_CDECL);
		/**
		 * @brief Checks whether a regular expression matches any part of the text
		 *
		 * If `ignoreCase` is `true`, letter case is ignored. An invalid expression logs an error and returns `false`.
		 */
		engine->RegisterGlobalFunction("bool jjRegexSearch(const string &in text, const string &in expression, bool ignoreCase = false)", asFUNCTION(jjRegexSearch), asCALL_CDECL);
		/**
		 * @brief Checks whether a regular expression matches any part of the text, with captured groups
		 *
		 * `results` receives the first match first and then each captured group, or nothing if there's no match.
		 */
		engine->RegisterGlobalFunction("bool jjRegexSearch(const string &in text, const string &in expression, array<string> &out results, bool ignoreCase = false)", asFUNCTION(jjRegexSearchWithResults), asCALL_CDECL);
		/**
		 * @brief Replaces every match of a regular expression in the text
		 *
		 * The replacement may refer to captured groups as `$1`, `$2` and so on, `$&` is the whole match and `$$` a
		 * dollar sign. If `ignoreCase` is `true`, letter case is ignored. An invalid expression logs an error and
		 * returns the text unchanged.
		 */
		engine->RegisterGlobalFunction("string jjRegexReplace(const string &in text, const string &in expression, const string &in replacement, bool ignoreCase= false)", asFUNCTION(jjRegexReplace), asCALL_CDECL);

		/**
		 * @brief Whether picking up ammo of a new weapon switches to it automatically
		 *
		 * Always `true`.
		 */
		engine->RegisterGlobalProperty("const bool jjAutoWeaponChange", &jjAutoWeaponChange);
		/**
		 * @brief Identifier of the script module that reads it
		 *
		 * Meant to be passed to @ref jjSendPacket() and @ref jjPLAYER::hasPrivilege(). 0 for the level
		 * script, the number of a mutator is the same on all machines.
		 */
		engine->RegisterGlobalFunction("int get_jjScriptModuleID()", asFUNCTION(getScriptModuleID), asCALL_CDECL);
		/**
		 * @brief Number of game ticks elapsed in the level
		 *
		 * The game runs at 70 ticks per second. The counter never goes back, not even when a player dies and the level
		 * returns to a checkpoint.
		 */
		engine->RegisterGlobalProperty("const int jjGameTicks", &_scriptTick);
		/**
		 * @brief Number of game ticks elapsed while the game was actually running
		 *
		 * Meant to exclude time spent paused or waiting for a multiplayer game to start.
		 * @partialsupport Currently the same as @ref jjGameTicks, which doesn't count paused time either, but
		 * multiplayer games waiting to start are counted.
		 */
		engine->RegisterGlobalFunction("uint get_jjActiveGameTicks()", asFUNCTION(GetActiveGameTicks), asCALL_CDECL);
		/**
		 * @brief Frame counter used to time drawing and automatic layer movement
		 *
		 * Follows the same 70-per-second clock as @ref jjGameTicks.
		 */
		engine->RegisterGlobalProperty("const int jjRenderFrame", &renderFrame);
		/** @brief Average number of frames drawn per second */
		engine->RegisterGlobalFunction("int get_jjFPS()", asFUNCTION(GetFPS), asCALL_CDECL);
		/**
		 * @brief Whether content of the later game version with Lori is available
		 *
		 * `true` if Lori's sprites are installed. It also decides how @ref ANIM::Set values are numbered.
		 */
		engine->RegisterGlobalProperty("const bool jjIsTSF", &versionTSF);
		/**
		 * @brief Whether the local player is logged in as an administrator of the server
		 *
		 * The host of a server always is, a client is once the server made it one.
		 */
		engine->RegisterGlobalFunction("bool get_jjIsAdmin()", asFUNCTION(isAdmin), asCALL_CDECL);
		/** @brief Whether this instance of the game hosts a multiplayer server */
		engine->RegisterGlobalProperty("const bool jjIsServer", &isServer);
		/**
		 * @brief Current difficulty
		 *
		 * 0 for Easy, 1 for Normal and 2 for Hard. Assigning it also changes @ref jjDifficultyNext.
		 * @partialsupport Assigning a value outside this range (such as 3 for Turbo) is ignored.
		 */
		engine->RegisterGlobalFunction("int get_jjDifficulty()", asFUNCTION(GetDifficulty), asCALL_CDECL);
		/** @brief Sets the current difficulty */
		engine->RegisterGlobalFunction("int set_jjDifficulty(int)", asFUNCTION(SetDifficulty), asCALL_CDECL);
		/**
		 * @brief Difficulty to use for the next level
		 *
		 * Starts as the current difficulty. Values outside 0 to 2 keep the current difficulty.
		 * @partialsupport Turbo (3) isn't supported.
		 */
		engine->RegisterGlobalProperty("int jjDifficultyNext", &DifficultyForNextLevel);
		/**
		 * @brief Difficulty the level was started with
		 *
		 * Unlike @ref jjDifficulty, it doesn't change when a script assigns a new difficulty.
		 */
		engine->RegisterGlobalProperty("const int jjDifficultyOrig", &DifficultyAtLevelStart);

		engine->RegisterGlobalFunction("string get_jjLevelFileName()", asFUNCTION(getLevelFileName), asCALL_CDECL);
		engine->RegisterGlobalFunction("string get_jjLevelName()", asFUNCTION(getCurrLevelName), asCALL_CDECL);
		engine->RegisterGlobalFunction("void set_jjLevelName(const string &in)", asFUNCTION(setCurrLevelName), asCALL_CDECL);
		/**
		 * @brief File name of the music of the level in lower case
		 *
		 * To play a different track, use @ref jjMusicLoad(). A temporary one doesn't change it.
		 */
		engine->RegisterGlobalFunction("string get_jjMusicFileName()", asFUNCTION(get_jjMusicFileName), asCALL_CDECL);
		engine->RegisterGlobalFunction("string get_jjTilesetFileName()", asFUNCTION(get_jjTilesetFileName), asCALL_CDECL);
		/**
		 * @brief Number of static tiles currently available in the level
		 *
		 * Doesn't count animated or flipped tiles. Grows when @ref jjTilesFromTileset() adds tiles.
		 */
		engine->RegisterGlobalProperty("const uint jjTileCount", &numberOfTiles);

		/**
		 * @brief Text strings of the level, indexed from 0
		 *
		 * Used by Text events and by bosses that display a message. Scripts may replace them; a new string is shown
		 * with the same formatting as the texts stored in the level.
		 */
		engine->RegisterGlobalFunction("string get_jjHelpStrings(uint)", asFUNCTION(get_jjHelpStrings), asCALL_CDECL);
		/** @brief Sets a text string of the level */
		engine->RegisterGlobalFunction("void set_jjHelpStrings(uint, const string &in)", asFUNCTION(set_jjHelpStrings), asCALL_CDECL);

		engine->SetDefaultNamespace("GAME");
		/** @brief State of a multiplayer game */
		engine->RegisterEnum("State");
		engine->RegisterEnumValue("State", "STOPPED", gameSTOPPED);		///< Game is stopped
		engine->RegisterEnumValue("State", "STARTED", gameSTARTED);		///< Game is running
		engine->RegisterEnumValue("State", "PAUSED", gamePAUSED);		///< Game is paused, only possible with a time limit
		engine->RegisterEnumValue("State", "PREGAME", gamePREGAME);		///< Waiting for the game to start
		engine->RegisterEnumValue("State", "OVERTIME", gameOVERTIME);	///< Time limit ran out with no winner yet
		/** @brief Base game mode, regardless of any custom mode built on top of it */
		engine->RegisterEnum("Mode");
		engine->RegisterEnumValue("Mode", "SP", GM_SP);					///< Single player
		engine->RegisterEnumValue("Mode", "COOP", GM_COOP);				///< Cooperative
		engine->RegisterEnumValue("Mode", "BATTLE", GM_BATTLE);			///< Battle
		engine->RegisterEnumValue("Mode", "CTF", GM_CTF);				///< Capture the flag
		engine->RegisterEnumValue("Mode", "TREASURE", GM_TREASURE);		///< Treasure hunt
		engine->RegisterEnumValue("Mode", "RACE", GM_RACE);				///< Race
		/** @brief Custom game mode built on top of a base mode */
		engine->RegisterEnum("Custom");
		engine->RegisterEnumValue("Custom", "NOCUSTOM", 0);				///< No custom mode, only the base mode applies
		engine->RegisterEnumValue("Custom", "RT", 1);					///< Roast tag
		engine->RegisterEnumValue("Custom", "LRS", 2);					///< Last rabbit standing
		engine->RegisterEnumValue("Custom", "XLRS", 3);					///< Extended last rabbit standing
		engine->RegisterEnumValue("Custom", "PEST", 4);					///< Pestilence
		engine->RegisterEnumValue("Custom", "TB", 11);					///< Team battle
		engine->RegisterEnumValue("Custom", "JB", 12);					///< Jailbreak
		engine->RegisterEnumValue("Custom", "DCTF", 13);				///< Death capture the flag
		engine->RegisterEnumValue("Custom", "FR", 14);					///< Flag run
		engine->RegisterEnumValue("Custom", "TLRS", 15);				///< Team last rabbit standing
		engine->RegisterEnumValue("Custom", "DOM", 16);					///< Domination
		engine->RegisterEnumValue("Custom", "HEAD", 17);				///< Head hunters
		/** @brief Who can join the game */
		engine->RegisterEnum("Connection");
		engine->RegisterEnumValue("Connection", "LOCAL", gameLOCAL);		///< Local game only
		engine->RegisterEnumValue("Connection", "ONLINE", gameINTERNET);	///< Joinable over the internet
		engine->RegisterEnumValue("Connection", "LAN", gameLAN_TCP);		///< Joinable over the local network
		engine->SetDefaultNamespace("");
		engine->RegisterGlobalFunction("GAME::State get_jjGameState()", asFUNCTION(get_gameState), asCALL_CDECL);
		/**
		 * @brief Base mode of the current game
		 *
		 * Doesn't reflect a custom mode, see @ref jjGameCustom for that. Team modes are built on @ref GAME::CTF.
		 */
		engine->RegisterGlobalProperty("const GAME::Mode jjGameMode", &gameMode);
		/** @brief Custom mode of the current game, if any */
		engine->RegisterGlobalProperty("const GAME::Custom jjGameCustom", &customMode);
		/**
		 * @brief Whether players from other computers can join, and over which network
		 *
		 * @partialsupport An online session is always @ref GAME::ONLINE, the game doesn't tell a local network apart.
		 */
		engine->RegisterGlobalProperty("const GAME::Connection jjGameConnection", &partyMode);
	}

	void LevelScriptLoader::RegisterLegacyScreen(asIScriptEngine* engine)
	{
		/**
		 * @brief Whether the low detail video option is enabled
		 *
		 * Always `false`.
		 */
		engine->RegisterGlobalProperty("const bool jjLowDetail", &parLowDetail);
		/**
		 * @brief Color depth of the display in bits per pixel
		 *
		 * Always 16, so scripts use their full-color code paths.
		 */
		engine->RegisterGlobalProperty("const int jjColorDepth", &colorDepth);
		/**
		 * @brief Largest width a subscreen may have in the current level
		 *
		 * What a script set by the `/maxresolution` command of @ref jjChat(), otherwise the same as
		 * @ref jjSubscreenWidth. The view of the game doesn't change by it.
		 */
		engine->RegisterGlobalProperty("const int jjResolutionMaxWidth", &checkedMaxSubVideoWidth);
		/**
		 * @brief Largest height a subscreen may have in the current level
		 *
		 * What a script set by the `/maxresolution` command of @ref jjChat(), otherwise the same as
		 * @ref jjSubscreenHeight. The view of the game doesn't change by it.
		 */
		engine->RegisterGlobalProperty("const int jjResolutionMaxHeight", &checkedMaxSubVideoHeight);
		/**
		 * @brief Width of the game view in pixels
		 *
		 * The size the game renders at, which may differ from the size of the window.
		 */
		engine->RegisterGlobalProperty("const int jjResolutionWidth", &realVideoW);
		/**
		 * @brief Height of the game view in pixels
		 *
		 * The size the game renders at, which may differ from the size of the window.
		 */
		engine->RegisterGlobalProperty("const int jjResolutionHeight", &realVideoH);
		/**
		 * @brief Width of a player's subscreen in pixels
		 *
		 * Equal to @ref jjResolutionWidth with a single local player, smaller when the screen is split.
		 */
		engine->RegisterGlobalProperty("const int jjSubscreenWidth", &subVideoW);
		/**
		 * @brief Height of a player's subscreen in pixels
		 *
		 * Equal to @ref jjResolutionHeight with a single local player, smaller when the screen is split.
		 */
		engine->RegisterGlobalProperty("const int jjSubscreenHeight", &subVideoH);
		/** @brief Saves a picture of the screen @partialsupport Currently not supported, always returns `false`. */
		engine->RegisterGlobalFunction("bool jjTakeScreenshot(const string &in filename = '')", asFUNCTION(requestScreenshot), asCALL_CDECL);
		engine->RegisterGlobalFunction("int get_jjBorderWidth()", asFUNCTION(getBorderWidth), asCALL_CDECL);
		engine->RegisterGlobalFunction("int get_jjBorderHeight()", asFUNCTION(getBorderHeight), asCALL_CDECL);
		engine->RegisterGlobalFunction("bool get_jjVerticalSplitscreen()", asFUNCTION(getSplitscreenType), asCALL_CDECL);
		engine->RegisterGlobalFunction("bool set_jjVerticalSplitscreen(bool)", asFUNCTION(setSplitscreenType), asCALL_CDECL);

		// There's no aiming by the mouse, scripts aim by the keys then (SE weapons ask for both)
		static bool allowsMouseAim = true, mouseAim = false, alwaysRunning = false;
		/**
		 * @brief Whether the server allows aiming by the mouse
		 *
		 * Always `true`, as JJ2+ has it by default.
		 */
		engine->RegisterGlobalProperty("const bool jjAllowsMouseAim", &allowsMouseAim);
		/**
		 * @brief Whether the local player aims by the mouse
		 *
		 * Always `false`, the game has no aiming by the mouse.
		 */
		engine->RegisterGlobalProperty("const bool jjMouseAim", &mouseAim);
		/**
		 * @brief Whether the local player runs without holding the key
		 *
		 * Always `false`, the game has no such option.
		 */
		engine->RegisterGlobalProperty("const bool jjAlwaysRunning", &alwaysRunning);

		/** @brief Whether players of the same team can hurt each other */
		engine->RegisterGlobalFunction("bool get_jjFriendlyFire()", asFUNCTION(get_jjFriendlyFire), asCALL_CDECL);

		// Options of a server of JJ2+, off as they're without one
		static bool allowsFireball = false, strongPowerups = false, allowsReady = false, allowsWalljump = false, noBlink = false,
			noMovement = false, quirks = false;
		/** @brief Whether players can use the `/ready` command, always `false` */
		engine->RegisterGlobalProperty("const bool jjAllowsReady", &allowsReady);
		/** @brief Whether players can jump off walls, always `false` */
		engine->RegisterGlobalProperty("const bool jjAllowsWalljump", &allowsWalljump);
		/** @brief Whether players don't blink after a hit, always `false` */
		engine->RegisterGlobalProperty("const bool jjNoBlink", &noBlink);
		/** @brief Whether the server doesn't let players move, always `false` */
		engine->RegisterGlobalProperty("const bool jjNoMovement", &noMovement);
		/** @brief Whether the server keeps some errors of the original game tests are made for, always `false` */
		engine->RegisterGlobalProperty("const bool jjQuirks", &quirks);
		/**
		 * @brief Whether weapon 8 is the fireball instead of the pepper spray
		 *
		 * Always `false`.
		 */
		engine->RegisterGlobalProperty("const bool jjAllowsFireball", &allowsFireball);
		/**
		 * @brief Whether the server enabled stronger powered-up weapons
		 *
		 * Always `false`.
		 */
		engine->RegisterGlobalProperty("const bool jjStrongPowerups", &strongPowerups);

		/** @brief Score needed to win a competitive game, 0 outside of multiplayer */
		engine->RegisterGlobalProperty("const int jjMaxScore", &maxScore);
		engine->RegisterGlobalFunction("int get_jjTeamScore(TEAM::Color)", asFUNCTION(get_teamScore), asCALL_CDECL);
		engine->RegisterGlobalFunction("int get_jjMaxHealth()", asFUNCTION(GetMaxHealth), asCALL_CDECL);
		/**
		 * @brief Whether missing health is shown as empty hearts in the HUD
		 *
		 * Always `false`.
		 */
		engine->RegisterGlobalProperty("const bool jjShowMaxHealth", &jjShowMaxHealth);
		engine->RegisterGlobalFunction("int get_jjStartHealth()", asFUNCTION(GetStartHealth), asCALL_CDECL);

		/** @brief Whether any player is a zombie in Pestilence */
		engine->RegisterGlobalFunction("bool get_jjDoZombiesAlreadyExist()", asFUNCTION(get_doZombiesAlreadyExist), asCALL_CDECL);
		/** @brief Player with the fewest points in Roast Tag, anyone can roast them, or `null` */
		engine->RegisterGlobalFunction("jjPLAYER@ get_jjBottomFeeder()", asFUNCTION(get_bottomFeeder), asCALL_CDECL);
		/** @brief Player holding Eva's Ring in Roast Tag, or `null` */
		engine->RegisterGlobalFunction("jjPLAYER@ get_jjTokenOwner()", asFUNCTION(get_tokenOwner), asCALL_CDECL);
	}
}

#endif
