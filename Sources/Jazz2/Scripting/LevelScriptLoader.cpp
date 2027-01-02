#if defined(WITH_ANGELSCRIPT)

#include "LevelScriptLoader.h"
#include "Legacy/AnimationTables.h"
#include "Legacy/Common.h"
#include "Legacy/EventTranslator.h"
#include "Legacy/ObjectHost.h"
#include "Legacy/WorldCanvas.h"
#include "RegisterMath.h"
#include "RegisterRef.h"
#include "RegisterString.h"
#include "RegisterArray.h"
#include "RegisterDictionary.h"
#if defined(WITH_IMGUI)
#	include "RegisterImGuiBindings.h"
#endif
#include "ScriptActorWrapper.h"
#include "ScriptDebugger.h"
#include "ScriptPlayerWrapper.h"

#include "../ContentResolver.h"
#include "../LevelHandler.h"
#include "../PreferencesCache.h"
#include "../Actors/ActorBase.h"
#include "../Actors/Player.h"
#include "../Compatibility/AnimSetMapping.h"
#include "../Compatibility/EventConverter.h"
#include "../Compatibility/JJ2Strings.h"
#if defined(WITH_LEVEL_PACKS)
#	include "../LevelPacks/LevelPackLibrary.h"
#endif
#if defined(WITH_MULTIPLAYER)
#	include "../Multiplayer/MpLevelHandler.h"
#endif
#include "../Rendering/PlayerViewport.h"
#include "../UI/HUD.h"
#include "../UI/InGameConsole.h"

#include "../../nCine/Application.h"
#include "../../nCine/Base/FrameTimer.h"
#include "../../nCine/Base/Random.h"
#include "../../nCine/Graphics/RenderResources.h"
#include "../../nCine/Graphics/Texture.h"
#include "../../nCine/Graphics/Viewport.h"

#include <cfloat>

#include <Containers/StringUtils.h>

// Without namespace for shorter log messages
static void asScript(String& msg)
{
	LOGI("{}", msg.data());
#if defined(WITH_ANGELSCRIPT_DEBUGGER)
	Jazz2::Scripting::ScriptDebugger::Output(msg);
#endif
}

namespace Jazz2::Scripting
{
	// The pages of the help screen of JJ2+ a script adds in onHelp(), only declared, the game has no such screen
	static constexpr StringView LegacyHelpPages = R"(
namespace HELP {
	enum Image { FLOATLEFT, FLOATRIGHT, TOPLEFT, TOPCENTER, TOPRIGHT, LEFT, RIGHT }
}
class jjHELPPARAGRAPH {
	jjHELPPARAGRAPH(const string &in text, const jjANIMFRAME@ image = null, HELP::Image position = HELP::FLOATLEFT,
		STRING::Size textSize = STRING::SMALL, STRING::Alignment textAlignment = STRING::LEFT) {}
	jjHELPPARAGRAPH(const string &in text, const jjANIMATION@ image, HELP::Image position = HELP::FLOATLEFT,
		STRING::Size textSize = STRING::SMALL, STRING::Alignment textAlignment = STRING::LEFT) {}
}
class jjHELPPAGE {
	string tags;
	jjHELPPAGE(array<jjHELPPARAGRAPH@> &in paragraphs, const string &in tags, const string &in title = "") {
		this.tags = tags;
	}
}
)"_s;

	// MLLE::Setup() of the include of weapons of MLLE, in place of it: the game already plays by the options of the weapons
	// of the level (see Formats::WeaponsChunk), the weapons of the script are set up with a hook they share, and then the
	// rest of what it sets up. The hook tells which sprites the weapons show on the screen, so the editor shows them too,
	// and the game draws its own HUD of a weapon with that sprite as the icon, unless the weapon draws the ammo itself.
	// The hook is there for any weapon the script names, the script calls it also if the options couldn't be read.
	static constexpr StringView MlleWeaponsSetup = R"(
namespace MLLE {
	se::WeaponHook@ WeaponHook;

	class _WeaponHook : se::DefaultWeaponHook {
		private array<bool> _drawsOwnAmmo(9);
		_WeaponHook() { super(); }
		_WeaponHook(uint8 packetID) { super(packetID); }
		void setWeaponSprite(uint number, bool powerup, const ::jjANIMATION@ anim) override {
			se::DefaultWeaponHook::setWeaponSprite(number, powerup, anim);
			if (anim !is null)
				_SetWeaponSprite(number, powerup, anim.firstFrame, anim.frameCount);
		}
		void resetCallbacks(uint number) override {
			se::DefaultWeaponHook::resetCallbacks(number);
			if (number >= 1 && number <= 9)
				_drawsOwnAmmo[number - 1] = false;
		}
		void setDrawingCallback(uint number, se::DrawingCallback@ callback) override {
			se::DefaultWeaponHook::setDrawingCallback(number, callback);
			if (number >= 1 && number <= 9)
				_drawsOwnAmmo[number - 1] = (callback !is null);
		}
		bool drawAmmo(::jjPLAYER@ player, ::jjCANVAS@ canvas) override {
			if (player !is null && player.currWeapon >= 1 && player.currWeapon <= 9 && !_drawsOwnAmmo[player.currWeapon - 1] && _GameDrawsWeaponHud(player))
				return true;
			return se::DefaultWeaponHook::drawAmmo(player, canvas);
		}
	}

	bool Setup(array<MLLEWeaponApply@> weapons) {
		for (uint slot = 1; slot <= weapons.length && slot <= 9; ++slot) {
			if (weapons[slot - 1] is null)
				continue;
			if (WeaponHook is null) {
				int16 hookArgument = _GetWeaponHookArgument();
				@WeaponHook = (hookArgument < 0 ? _WeaponHook() : _WeaponHook(uint8(hookArgument)));
			}
			jjSTREAM parameters;
			if (_GetWeaponParams(slot, parameters))
				weapons[slot - 1].Apply(slot, WeaponHook, parameters, _GetWeaponAmmoCrate(slot));
		}
		return Setup();
	}
}

shared interface MLLEWeaponApply { bool Apply(uint, se::WeaponHook@ = null, jjSTREAM@ = null, uint8 = 0); }
)"_s;

	static float asFractionf(float v)
	{
		float intPart;
		return modff(v, &intPart);
	}

	static std::int32_t asRandom()
	{
		return Random().Next();
	}

	static std::int32_t asRandom(std::int32_t max)
	{
		return Random().Fast(0, max);
	}

	static float asRandom(float min, float max)
	{
		return Random().FastFloat(min, max);
	}

	// The rest of the math add-on of AngelScript, which JJ2+ ships whole
	static bool asCloseTo(float a, float b, float epsilon)
	{
		// The same relative test as the add-on, so a script compares exactly as it does in JJ2+
		if (a == b) {
			return true;
		}
		float diff = fabsf(a - b);
		if ((a == 0.0f || b == 0.0f) && (diff < epsilon)) {
			return true;
		}
		// The add-on divides in double precision (fabs of floats)
		return (diff / (fabs(a) + fabs(b)) < epsilon);
	}

	static bool asCloseToDouble(double a, double b, double epsilon)
	{
		if (a == b) {
			return true;
		}
		double diff = fabs(a - b);
		if ((a == 0.0 || b == 0.0) && (diff < epsilon)) {
			return true;
		}
		return (diff / (fabs(a) + fabs(b)) < epsilon);
	}

	static float asFloatFromIEEE(std::uint32_t raw)
	{
		float value;
		std::memcpy(&value, &raw, sizeof(value));
		return value;
	}

	static std::uint32_t asFloatToIEEE(float value)
	{
		std::uint32_t raw;
		std::memcpy(&raw, &value, sizeof(raw));
		return raw;
	}

	static double asDoubleFromIEEE(std::uint64_t raw)
	{
		double value;
		std::memcpy(&value, &raw, sizeof(value));
		return value;
	}

	static std::uint64_t asDoubleToIEEE(double value)
	{
		std::uint64_t raw;
		std::memcpy(&raw, &value, sizeof(raw));
		return raw;
	}

	// Far longer than any script needs also on a slow device, only an endless loop gets there
	static constexpr std::uint32_t LoadTimeLimitSecs = 120;
	static constexpr std::uint32_t CallTimeLimitSecs = 20;

	LevelScriptLoader::LevelScriptLoader(LevelHandler* levelHandler)
		: _levelHandler(levelHandler), _collectedModule(-1), _onLevelUpdateLastFrame(1), _firstTick(-1), _scriptTick(0), _drawingHud(false), _enabledCallbacks(NoInit, 256), _reportsPlayerState(false), _discardsPlayerState(false), _scriptCallDepth(0), _standInPlayer(nullptr), _standsInForEveryone(false), _inRemoteCallback(false), _localPlayerHookDepth(0), _hookPlayer(nullptr), _inLevelTick(false), _addingScriptObject(false), _nextFireSequence(0), _recordingDraws(nullptr), _recordsObjectDraws(false), _drawPlayerID(-1), _effectObject(nullptr), _gameDrawsWeaponHud(false), _particlesDrawPending(false), _isLevelRestored(false), _levelLoadDone(false), _levelBeginDone(false)
	{
		_hookCanvas = std::make_unique<jjCANVAS>(nullptr, Vector2f::Zero, 0.0f, nullptr, std::uint16_t(0), std::uint16_t(0));
		_hookPlayerDraw = std::make_unique<Legacy::jjPLAYERDRAW>();
		_modules.emplace_back();
	}

	LevelScriptLoader::LevelScriptLoader(LevelHandler* levelHandler, StringView scriptPath, StringView scriptText, ArrayView<const ScriptMutator> mutators)
		: LevelScriptLoader(levelHandler)
	{
		_scriptPath = scriptPath;
		if (!scriptText.empty()) {
			_scriptText = scriptText;
			_scriptTextPath = fs::GetAbsolutePath(scriptPath);
		}
		// jjDifficultyOrig, as jjDifficulty is when the level starts (scripts limit the speed of platforms by it)
		switch (levelHandler->_difficulty) {
			case GameDifficulty::Easy: DifficultyAtLevelStart = 0; break;
			default: DifficultyAtLevelStart = 1; break;
			case GameDifficulty::Hard: DifficultyAtLevelStart = 2; break;
		}
		DifficultyForNextLevel = DifficultyAtLevelStart;

		// The IDs of the animation sets differ between the versions of the game (see Legacy::AnimationTables), and only
		// 1.24 has Lori, so whether her sprites were converted tells which one it is
		{
			ContentResolver::SpriteSheet sheet;
			versionTSF = ContentResolver::Get().ReadSpriteSheet("Lori/idle.aura"_s, sheet, false);
		}

		for (const ScriptMutator& mutator : mutators) {
			_modules.emplace_back().Mutator = mutator;
		}
		auto reportFailure = [this, levelHandler, scriptPath](std::size_t moduleIndex) {
			if (moduleIndex == 0) {
				LOGE("Cannot compile the script \"{}\"", scriptPath);
				levelHandler->_console->WriteLine(UI::MessageLevel::Error, "Cannot compile the script. Please correct the code and try again."_s);
			} else {
				const ScriptMutator& mutator = _modules[moduleIndex].Mutator;
				LOGE("Cannot compile mutator \"{}\"", mutator.Path);
				levelHandler->_console->WriteLine(UI::MessageLevel::Error, Death::format("Cannot compile mutator \"{}\"", mutator.Name));
			}
		};

		// Read all scripts first, the one of the level decides about the context, without it the first mutator
		const HashMap<String, bool> definedSymbols = GetDefinedSymbols();
		SmallVector<ScriptBuildInput, 1> inputs(_modules.size());
		ScriptContextType contextType = ScriptContextType::Unknown;
		for (std::size_t i = 0; i < _modules.size(); i++) {
			if (i == 0 && scriptPath.empty()) {
				continue;
			}
			_collectedModule = std::int32_t(i);
			ScriptContextType moduleContextType = (i == 0 ? Collect(scriptPath, definedSymbols, inputs[i])
				: CollectAdditional(_modules[i].Mutator.Path, definedSymbols, inputs[i]));
			if (moduleContextType == ScriptContextType::Unknown) {
				reportFailure(i);
			} else if (contextType == ScriptContextType::Unknown) {
				contextType = moduleContextType;
			}
		}
		_collectedModule = -1;
		if (contextType == ScriptContextType::Unknown) {
			return;
		}

		StringView contextName = (contextType == ScriptContextType::Legacy ? "Legacy"_s : "Standard"_s);
		LOGD("Compiling script \"{}\" with \"{}\" context", scriptPath, contextName);
#if defined(DEATH_DEBUG)
		levelHandler->_console->WriteLine(UI::MessageLevel::Debug, Death::format("Compiling script with \"{}\" context", contextName));
#endif
		PrepareEngine(contextType);

		bool isAnyBuilt = false;
		if (inputs[0].ContextType != ScriptContextType::Unknown) {
			if (Build(inputs[0]) == ScriptBuildResult::Success) {
				_modules[0].Module = GetMainModule();
				isAnyBuilt = true;
				LOGD("Script \"{}\" compiled successfully", scriptPath);
			} else {
				reportFailure(0);
			}
		}
		for (std::size_t i = 1; i < _modules.size(); i++) {
			if (inputs[i].ContextType == ScriptContextType::Unknown) {
				continue;
			}
			ScriptModule& module = _modules[i];
			if (inputs[i].ContextType != contextType) {
				LOGE("Mutator \"{}\" cannot run together with scripts of the \"{}\" context", module.Mutator.Name, contextName);
				levelHandler->_console->WriteLine(UI::MessageLevel::Error, Death::format("Mutator \"{}\" can't run in this level", module.Mutator.Name));
				continue;
			}
			module.Module = BuildAdditional(Death::format("Mutator{}", i).data(), inputs[i]);
			if (module.Module == nullptr) {
				reportFailure(i);
				continue;
			}
			isAnyBuilt = true;
			LOGI("Mutator \"{}\" loaded from \"{}\"", module.Mutator.Name, module.Mutator.Path);
		}
		if (!isAnyBuilt) {
			return;
		}

		// Loading can take a while on a slow device
		SetTimeLimit(LoadTimeLimitSecs);

		// Enable all callbacks by default
		_enabledCallbacks.setAll();
		ResolveHooks();

		// Snapshot the level's palette so scripts see it via jjPalette and can restore it via jjPAL::reset()
		CaptureLevelPalette();
	}

	HashMap<String, bool> LevelScriptLoader::GetDefinedSymbols()
	{
		return {
#if defined(DEATH_TARGET_ANDROID)
			{ "TARGET_ANDROID"_s, true },
#elif defined(DEATH_TARGET_APPLE)
			{ "TARGET_APPLE"_s, true },
#	if defined(DEATH_TARGET_IOS)
			{ "TARGET_IOS"_s, true },
#	endif
#elif defined(DEATH_TARGET_EMSCRIPTEN)
			{ "TARGET_EMSCRIPTEN"_s, true },
#elif defined(DEATH_TARGET_WINDOWS)
			{ "TARGET_WINDOWS"_s, true },
#	if defined(DEATH_TARGET_WINDOWS_RT)
			{ "TARGET_WINDOWS_RT"_s, true },
#	endif
#elif defined(DEATH_TARGET_SWITCH)
			{ "TARGET_SWITCH"_s, true },
#elif defined(DEATH_TARGET_UNIX)
			{ "TARGET_UNIX"_s, true },
#endif

#if defined(DEATH_TARGET_BIG_ENDIAN)
			{ "TARGET_BIG_ENDIAN"_s, true },
#endif
#if defined(DEATH_TARGET_CONSTRAINED_MEMORY)
			{ "TARGET_CONSTRAINED_MEMORY"_s, true },
#endif

#if defined(WITH_AUDIO)
			{ "WITH_AUDIO"_s, true },
#endif
#if defined(WITH_VORBIS)
			{ "WITH_VORBIS"_s, true },
#endif
#if defined(WITH_OPENMPT)
			{ "WITH_OPENMPT"_s, true },
#endif
#if defined(WITH_XMP)
			{ "WITH_XMP"_s, true },
#endif
#if defined(WITH_IMGUI)
			{ "WITH_IMGUI"_s, true },
#endif
#if defined(WITH_THREADS)
			{ "WITH_THREADS"_s, true },
#endif
			{ "Resurrection"_s, true }
		};
	}

	void LevelScriptLoader::PrepareEngine(ScriptContextType contextType)
	{
		SetContextType(contextType);
		RegisterBuiltInFunctions(GetEngine(), contextType);
		switch (contextType) {
			case ScriptContextType::Legacy:
				RegisterLegacyFunctions(GetEngine());
				// Strings of JJ2+ are bytes of Windows-1252 as they're written, `§1` of a text is 0xA7 there (the default
				// UTF-8 scanner made it 0xC2 0xA7, drawn as `Â§`) - the text is recoded when it's drawn
				GetEngine()->SetEngineProperty(asEP_SCRIPT_SCANNER, 0);
				// The language as the older AngelScript of JJ2+ has it
				GetEngine()->SetEngineProperty(asEP_ALLOW_NONCONST_IMPLICIT_THIS_CALL, true);
				GetEngine()->SetEngineProperty(asEP_MEMBER_INIT_MODE, 0);
				GetEngine()->SetEngineProperty(asEP_FOREACH_SUPPORT, false);
				// JJ2+ allows `this.x` of a private `x` of the parent class, so it's only a warning
				GetEngine()->SetEngineProperty(asEP_PRIVATE_PROP_AS_PROTECTED, true);
				// SE weapons name a variable `using`
				GetEngine()->SetEngineProperty(asEP_USING_KEYWORD, false);
				// Scripts have a global variable or a function with a namespace of an enum before it (`SOUND::MySamples`)
				GetEngine()->SetEngineProperty(asEP_EXPLICIT_NAMESPACE_FALLBACK, true);
				// Scripts pass constant arrays to functions that don't say they don't change them, and mask angles in floats
				GetEngine()->SetEngineProperty(asEP_OLDER_CONVERSIONS, true);
				break;
			case ScriptContextType::Standard:
				RegisterStandardFunctions(GetEngine(), GetMainModule());
#if defined(WITH_ANGELSCRIPT_MIXINS)
				GetEngine()->SetEngineProperty(asEP_ALLOW_MIXIN_FUNCTIONS, true);
#endif
				break;
		}

		// The global variables are initialized in OnLevelLoad(), once the players exist - scripts of JJ2+ take them in the
		// initializers of their variables (`int oldScore = jjLocalPlayers[0].score;`), and the script is built before
		GetEngine()->SetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD, false);
	}

	void LevelScriptLoader::ResolveHooks()
	{
		for (ScriptModule& module : _modules) {
			asIScriptModule* m = module.Module;
			if (m == nullptr) {
				continue;
			}
			switch (GetContextType()) {
				case ScriptContextType::Legacy:
					module.OnLevelUpdate = m->GetFunctionByDecl("void onMain()");
					module.OnDrawAmmo = m->GetFunctionByDecl("bool onDrawAmmo(jjPLAYER@ player, jjCANVAS@ canvas)");
					module.OnDrawHealth = m->GetFunctionByDecl("bool onDrawHealth(jjPLAYER@ player, jjCANVAS@ canvas)");
					module.OnDrawLives = m->GetFunctionByDecl("bool onDrawLives(jjPLAYER@ player, jjCANVAS@ canvas)");
					module.OnDrawPlayerTimer = m->GetFunctionByDecl("bool onDrawPlayerTimer(jjPLAYER@ player, jjCANVAS@ canvas)");
					module.OnDrawScore = m->GetFunctionByDecl("bool onDrawScore(jjPLAYER@ player, jjCANVAS@ canvas)");
					module.OnDrawGameModeHUD = m->GetFunctionByDecl("bool onDrawGameModeHUD(jjPLAYER@ player, jjCANVAS@ canvas)");
					// The old form with the player in `p` comes first, as in JJ2+
					module.OnPlayer = m->GetFunctionByDecl("void onPlayer()");
					if (module.OnPlayer == nullptr) {
						module.OnPlayer = m->GetFunctionByDecl("void onPlayer(jjPLAYER@)");
					}
					// Runs before onPlayer() within the same tick, which is where a script belongs that wants to change what
					// the player believes its controls are doing (see jjPLAYER's key properties)
					module.OnPlayerInput = m->GetFunctionByDecl("void onPlayerInput(jjPLAYER@)");
					module.OnPlayerDraw = m->GetFunctionByDecl("void onPlayerDraw(jjPLAYERDRAW&)");
					module.OnObjectHit = m->GetFunctionByDecl("void onObjectHit(jjOBJ@, jjOBJ@, jjPLAYER@, int)");
					for (std::int32_t i = 0; i < 8; i++) {
						char decl[64];
						std::size_t length = formatInto(decl, "void onDrawLayer{}(jjPLAYER@, jjCANVAS@)", i + 1);
						decl[length] = '\0';
						module.OnDrawLayer[i] = m->GetFunctionByDecl(decl);
					}
					break;
				case ScriptContextType::Standard:
					module.OnLevelUpdate = m->GetFunctionByDecl("void onLevelUpdate(float)");
					// TODO: Add draw callbacks
					break;
			}
		}
	}

	std::int32_t LevelScriptLoader::GetCurrentModuleIndex() const
	{
		if (_collectedModule >= 0) {
			return _collectedModule;
		}
		asIScriptContext* ctx = (_modules.size() > 1 ? asGetActiveContext() : nullptr);
		if (ctx == nullptr) {
			return 0;
		}
		// A function of a shared class belongs to none of them, then it's the one that called it
		for (asUINT i = 0, count = ctx->GetCallstackSize(); i < count; i++) {
			asIScriptFunction* func = ctx->GetFunction(i);
			asIScriptModule* called = (func != nullptr ? func->GetModule() : nullptr);
			for (std::size_t j = 0; j < _modules.size() && called != nullptr; j++) {
				if (_modules[j].Module == called) {
					return std::int32_t(j);
				}
			}
		}
		return 0;
	}

	std::uint32_t LevelScriptLoader::GetCurrentModuleID() const
	{
		std::int32_t moduleIndex = GetCurrentModuleIndex();
		return (moduleIndex > 0 ? _modules[moduleIndex].Mutator.ID : 0);
	}

	template<class TSetup, class TFinished>
	void LevelScriptLoader::CallModules(const char* decl, TSetup&& setup, TFinished&& finished)
	{
		for (std::size_t i = 0; i < _modules.size(); i++) {
			asIScriptFunction* func = (_modules[i].Module != nullptr ? _modules[i].Module->GetFunctionByDecl(decl) : nullptr);
			if (func == nullptr) {
				continue;
			}

			OnBeforeScriptCall();
			asIScriptContext* ctx = GetEngine()->RequestContext();

			ctx->Prepare(func);
			setup(ctx);
			std::int32_t r = ctx->Execute();
			if (r == asEXECUTION_EXCEPTION) {
				LogException(ctx);
			} else if (r == asEXECUTION_FINISHED) {
				finished(ctx);
			}

			GetEngine()->ReturnContext(ctx);
			OnAfterScriptCall();
		}
	}

#if defined(WITH_ANGELSCRIPT_HOT_RELOAD)
	bool LevelScriptLoader::CanHotReload() const
	{
		// Only where the script of this machine runs everything
		return (_levelHandler != nullptr && _scriptText.empty() && _levelHandler->IsLocalSession());
	}

	void LevelScriptLoader::CheckHotReload()
	{
		// The files are checked a few times a second
		if (!CanHotReload() || _lastHotReloadCheck.GetSecondsSince() < 0.5f) {
			return;
		}
		_lastHotReloadCheck = TimeStamp::Now();
		if (!HaveScriptFilesChanged()) {
			return;
		}

		SmallVector<ScriptMessage, 4> messages;
		std::uint32_t changedCount = 0, addedCount = 0;
		HotReloadResult result = HotReload(messages, changedCount, addedCount);

		UI::MessageLevel level;
		String text;
		switch (result) {
			case HotReloadResult::Reloaded:
				// It may have had errors until now
				_modules[0].Module = GetMainModule();
				ResolveHooks();
				level = UI::MessageLevel::Info;
				text = Death::format("Script reloaded - {} {} changed", changedCount, changedCount == 1 ? "function" : "functions");
				if (addedCount > 0) {
					text += Death::format(", {} added", addedCount);
				}
				break;
			case HotReloadResult::BuildFailed:
				level = UI::MessageLevel::Error;
				text = "Script not reloaded - it has errors"_s;
				break;
			default:
				level = UI::MessageLevel::Warning;
				text = "Script not reloaded - the level has to be restarted to apply the changes"_s;
				break;
		}

		LOGI("{}", text);
		if (_levelHandler->_console != nullptr) {
			_levelHandler->_console->WriteLine(level, text);
			// The first errors are enough to find them, all of them are in the log
			std::size_t shown = 0;
			for (const ScriptMessage& message : messages) {
				if (message.Type != asMSGTYPE_ERROR || shown >= 3) {
					continue;
				}
				_levelHandler->_console->WriteLine(level, message.Section.empty() ? message.Text
					: Death::format("{}({}): {}", fs::GetFileName(message.Section), message.Row, message.Text));
				shown++;
			}
		}
	}
#endif

	LevelScriptLoader::~LevelScriptLoader()
	{
		// Destructors of the script would use the level that's going away
		StopScript();
		_playerSandboxes.clear();
		// Release the reference each cached jjLAYER proxy holds (the script side may still hold its own references)
		for (auto& pair : _layerProxies) {
			if (pair.second != nullptr) {
				pair.second->Release();
			}
		}
		for (auto& pair : _tileProxies) {
			pair.second->Release();
		}
		// The objects of the game a script still drives stop now, while the script can still be released
		ReleaseObjects();
		// What the script drew refers to the graphics of the animation tables
		_worldCanvas = nullptr;
		_layerCanvas = nullptr;
		for (auto& pair : _spritePaletteOffsets) {
			if (pair.second >= 0) {
				ContentResolver::Get().ReleasePaletteOffset(pair.second);
			}
		}
		// Gives the graphics of the game back as they were, before anything else of the level goes
		_animTables = nullptr;
	}

	void LevelScriptLoader::CaptureLevelPalette()
	{
		auto palettes = ContentResolver::Get().GetPalettes();
		for (std::int32_t i = 0; i < ContentResolver::ColorsPerPalette; i++) {
			std::uint32_t c = palettes[i];
			jjPALCOLOR col;
			col.red = (std::uint8_t)(c & 0xFF);
			col.green = (std::uint8_t)((c >> 8) & 0xFF);
			col.blue = (std::uint8_t)((c >> 16) & 0xFF);
			jjPalette.setColorEntry((std::uint8_t)i, col);
			jjBackupPalette.setColorEntry((std::uint8_t)i, col);
			// The converter applies the palette MLLE would, so it's the one the level starts with
			_mllePalette.setColorEntry((std::uint8_t)i, col);
		}
	}

	bool LevelScriptLoader::OnReadScript(StringView absolutePath, String& content)
	{
		if (_scriptText.empty() || absolutePath != _scriptTextPath) {
			return false;
		}
		content = _scriptText;
		return true;
	}

	void LevelScriptLoader::OnScriptSectionAdded(StringView content)
	{
		// BEHAVIOR::DESTRUCTSCENERY, OBJECT::COLLAPSESCENERY etc. - scripts look the objects up by them or kill them to break
		// their tiles, without changing the templates (see SpawnSceneryObject())
		if (!_scriptUsesScenery && content.find("SCENERY"_s) != nullptr) {
			_scriptUsesScenery = true;
		}
		if (!_scriptFiresBullets && content.find("fireBullet"_s) != nullptr) {
			_scriptFiresBullets = true;
		}
	}

	void LevelScriptLoader::OnScriptStopped()
	{
		_levelHandler->_console->WriteLine(UI::MessageLevel::Error, "The script of this level was stopped, because it ran for too long"_s);
	}

	void LevelScriptLoader::OnAddGameSections(ScriptBuildInput& input)
	{
		switch (input.ContextType) {
			case ScriptContextType::Legacy:
				input.Sections.push_back({ "JJ2+ Help"_s, String::nullTerminatedGlobalView(LegacyHelpPages) });
				break;
			case ScriptContextType::Standard:
				input.Sections.push_back({ "__ActorBase"_s, ScriptActorWrapper::GetLibraryCode() });
				break;
			default:
				break;
		}
	}

	String LevelScriptLoader::OnProcessInclude(StringView includePath, StringView scriptPath)
	{
		// Skip MLLE files, because it's handled natively
		if (includePath.hasPrefix("MLLE-Include-"_s) && includePath.hasSuffix(".asc"_s)) {
			// The include of weapons (`MLLE-Include-1.5w.asc` and later) has MLLE::Setup() take the weapons of the script,
			// set up as the level has them (see Formats::WeaponsChunk) with the hook of SEweapon.asc it includes
			if (!includePath.hasSuffix("w.asc"_s) || !AddScriptSection("MLLE-Weapons", MlleWeaponsSetup)) {
				return {};
			}
			includePath = "SEweapon.asc"_s;
		}

		// A script of a server can include only files by a relative name, anything else could also be a share of another computer
		if (!Formats::LevelFile::IsSafeTileSetPath(includePath) && _levelHandler != nullptr && !_levelHandler->IsLocalSession()) {
			LOGW("Refused include \"{}\" with unsafe path", includePath);
			return {};
		}

		const ScriptModule& module = _modules[GetCurrentModuleIndex()];
		String path = FindServerFile(includePath);
		// Next to the script first, as a level with its own libraries has them, then in the files of the original game
		if (path.empty() && !scriptPath.empty()) {
			path = fs::FindPathCaseInsensitive(fs::CombinePath(fs::GetDirectoryName(scriptPath), includePath));
			if (!fs::IsReadableFile(path)) {
				path = {};
			}
		}
#if defined(WITH_LEVEL_PACKS)
		// A level of a pack has its libraries among the original files of the pack
		if (path.empty() && _levelHandler != nullptr) {
			path = LevelPacks::LevelPackLibrary::Get().FindOriginalFile(!module.Mutator.PackPath.empty() ? StringView(module.Mutator.PackPath)
				: _levelHandler->GetLevelName(), includePath);
			if (!fs::IsReadableFile(path)) {
				path = {};
			}
		}
#endif
		if (path.empty()) {
			path = fs::FindPathCaseInsensitive(fs::CombinePath(ContentResolver::Get().GetSourcePath(), includePath));
		}
		if (!fs::IsReadableFile(path)) {
			String borrowedPath = FindMissingFile(includePath);
			if (!borrowedPath.empty()) {
				path = Death::move(borrowedPath);
			}
		}
		AddRequiredFile(includePath, path, false);
		return path;
	}

	void LevelScriptLoader::OnProcessPragma(StringView content, ScriptContextType& contextType)
	{
		// #pragma target Resurrection - Changes script context type to Standard
		if (content == "target Resurrection"_s) {
			contextType = ScriptContextType::Standard;
			return;
		}

		// #pragma require "file" / #pragma offer "file" - the clients of an online game get the file too, as in JJ2+
		bool optional = content.hasPrefix("offer"_s);
		if (!optional && !content.hasPrefix("require"_s)) {
			return;
		}
		StringView quoted = content.exceptPrefix(optional ? 5 : 7).trimmed();
		if (quoted.size() <= 2 || (quoted[0] != '"' && quoted[0] != '\'')) {
			return;
		}
		// A comment can follow the name
		StringView end = quoted.exceptPrefix(1).find(quoted[0]);
		if (end == nullptr) {
			return;
		}
		StringView fileName = quoted.slice(quoted.begin() + 1, end.begin());
		if (fs::GetExtension(fileName) == "j2l"_s && quoted.suffix(end.end()).contains("MLLE-Generated"_s)) {
			// The converted level already has the layers from it
			return;
		}
		String path = FindScriptFilePath(fileName);
		if (path.empty() && !optional) {
			path = FindMissingFile(fileName);
		}
		AddRequiredFile(fileName, path, optional);
	}

	String LevelScriptLoader::FindMissingFile(StringView fileName) const
	{
#if defined(WITH_LEVEL_PACKS)
		// Authors forget to add libraries that everybody has from other packs, in JJ2 all of them are in one directory. Only
		// the server looks for them, its clients get what it found.
		if (!IsScriptOfServer() && IsScriptFileNameSafe(fileName)) {
			String path = LevelPacks::LevelPackLibrary::Get().FindFileOfAnyPack(fileName);
			if (fs::IsReadableFile(path)) {
				LOGI("File \"{}\" isn't in the level pack, the one of another pack is used", fileName);
				return path;
			}
		}
#endif
		return {};
	}

	String LevelScriptLoader::FindSharedFile(StringView fileName)
	{
		static constexpr StringView SharedExtensions[] = { "j2l"_s, "j2a"_s, "j2p"_s, "wav"_s, "png"_s, "bmp"_s, "pal"_s };
		String extension = StringUtils::lowercase(fs::GetExtension(fileName));
		if (std::find(std::begin(SharedExtensions), std::end(SharedExtensions), extension) == std::end(SharedExtensions)) {
			return {};
		}
		String path = FindMissingFile(fileName);
		OfferLoadedFile(fileName, path);
		return path;
	}

	String LevelScriptLoader::FindServerFile(StringView fileName, bool downloadedOnly) const
	{
#if defined(WITH_MULTIPLAYER)
		if (_levelHandler == nullptr) {
			return {};
		}
		if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler)) {
			std::int32_t moduleIndex = GetCurrentModuleIndex();
			return mpHandler->FindScriptAsset(fileName, downloadedOnly, moduleIndex > 0 ? StringView(_modules[moduleIndex].Mutator.Name) : StringView());
		}
#endif
		return {};
	}

	bool LevelScriptLoader::IsScriptOfServer() const
	{
#if defined(WITH_MULTIPLAYER)
		auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler);
		return (mpHandler != nullptr && !mpHandler->IsServer());
#else
		return false;
#endif
	}

	String LevelScriptLoader::GetStagingPath(StringView fileName, bool forWrite)
	{
		// As in JJ2+, a script of a server saves at most this many files on a client
		constexpr std::size_t MaxFilesOfServer = 16;

		String directory;
#if defined(WITH_MULTIPLAYER)
		if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler)) {
			directory = mpHandler->GetScriptStagingDirectory();
		}
#endif
		if (directory.empty()) {
			directory = fs::CombinePath(ContentResolver::Get().GetCachePath(), "Staging"_s);
		} else if (forWrite) {
			bool saved = false;
			for (const String& stagedFile : _stagedFiles) {
				saved |= StringUtils::equalsIgnoreCase(stagedFile, fileName);
			}
			if (!saved) {
				if (_stagedFiles.size() >= MaxFilesOfServer) {
					return {};
				}
				_stagedFiles.emplace_back(fileName);
			}
		}
		return fs::CombinePath(directory, fileName);
	}

	void LevelScriptLoader::AddRequiredFile(StringView fileName, StringView fullPath, bool optional)
	{
		if (!IsScriptFileNameSafe(fileName)) {
			return;
		}
		std::int32_t moduleIndex = GetCurrentModuleIndex();
		for (RequiredFile& file : _requiredFiles) {
			if (file.ModuleIndex == moduleIndex && StringUtils::equalsIgnoreCase(file.Name, fileName)) {
				// Required by one and offered by another is required
				file.Optional = (file.Optional && optional);
				return;
			}
		}
		_requiredFiles.push_back({ fileName, (fs::IsReadableFile(fullPath) ? String(fullPath) : String()), optional, moduleIndex });
	}

	void LevelScriptLoader::OfferLoadedFile(StringView fileName, StringView fullPath)
	{
		if (fullPath.empty() || IsScriptOfServer()) {
			return;
		}
		// A mutator can be among the files of the original game, which aren't for everybody
		StringView sourcePath = ContentResolver::Get().GetSourcePath();
		if (!sourcePath.empty() && NormalizePath(fullPath).hasPrefix(NormalizePath(sourcePath))) {
			return;
		}
		AddRequiredFile(fileName, fullPath, true);
	}

	bool LevelScriptLoader::IsRequiredFile(StringView fileName) const
	{
		std::int32_t moduleIndex = GetCurrentModuleIndex();
		for (const RequiredFile& file : _requiredFiles) {
			if (file.ModuleIndex == moduleIndex && StringUtils::equalsIgnoreCase(file.Name, fileName)) {
				return true;
			}
		}
		return false;
	}

	String LevelScriptLoader::FindModuleFile(StringView fileName) const
	{
		const ScriptModule& module = _modules[GetCurrentModuleIndex()];
		String path;
#if defined(WITH_LEVEL_PACKS)
		auto& library = LevelPacks::LevelPackLibrary::Get();
		if (!module.Mutator.PackPath.empty()) {
			path = library.FindOriginalFile(module.Mutator.PackPath, fileName);
			if (!path.empty() && fs::IsReadableFile(path)) {
				return path;
			}
		}
#endif
		if (!module.Mutator.Path.empty() && module.Mutator.PackPath.empty()) {
			path = fs::FindPathCaseInsensitive(fs::CombinePath(fs::GetDirectoryName(module.Mutator.Path), fileName));
			if (fs::IsReadableFile(path)) {
				return path;
			}
		}
#if defined(WITH_LEVEL_PACKS)
		if (_levelHandler != nullptr) {
			path = library.FindOriginalFile(_levelHandler->GetLevelName(), fileName);
			if (!path.empty() && fs::IsReadableFile(path)) {
				return path;
			}
		}
#endif
		// A file the script requires, which only another pack has (see FindMissingFile())
		std::int32_t moduleIndex = GetCurrentModuleIndex();
		for (const RequiredFile& file : _requiredFiles) {
			if (!file.Optional && !file.FullPath.empty() && file.ModuleIndex == moduleIndex && StringUtils::equalsIgnoreCase(file.Name, fileName)) {
				return file.FullPath;
			}
		}
		return {};
	}

	String LevelScriptLoader::FindPackTileSet(StringView tileSetName) const
	{
#if defined(WITH_LEVEL_PACKS)
		auto& library = LevelPacks::LevelPackLibrary::Get();
		const ScriptModule& module = _modules[GetCurrentModuleIndex()];
		if (!module.Mutator.PackPath.empty()) {
			String result = library.FindTileSet(module.Mutator.PackPath, tileSetName);
			if (!result.empty()) {
				return result;
			}
		}
		return library.FindTileSet(_levelHandler->GetLevelName(), tileSetName);
#else
		return {};
#endif
	}

	String LevelScriptLoader::FindScriptFilePath(StringView fileName) const
	{
		if (!IsScriptFileNameSafe(fileName)) {
			return {};
		}
		String path = FindServerFile(fileName);
		if (!path.empty()) {
			return path;
		}
		// Next to the script, among the files of the pack of the level, in the content, then among the files of the original game.
		// Levels next to the script are converted ones, scripts read only the original ones (`jjLayersFromLevel()`).
		if (GetCurrentModuleIndex() == 0 && !StringUtils::equalsIgnoreCase(fs::GetExtension(fileName), "j2l"_s)) {
			path = fs::FindPathCaseInsensitive(fs::CombinePath(fs::GetDirectoryName(_scriptPath), fileName));
			if (fs::IsReadableFile(path)) {
				return path;
			}
		}
		path = FindModuleFile(fileName);
		if (!path.empty()) {
			return path;
		}
		auto& resolver = ContentResolver::Get();
		path = resolver.FindContentFile(fileName);
		if (fs::IsReadableFile(path)) {
			return path;
		}
		path = fs::FindPathCaseInsensitive(fs::CombinePath(resolver.GetSourcePath(), fileName));
		return (fs::IsReadableFile(path) ? path : String());
	}

	String LevelScriptLoader::FindOriginalScript(StringView cachedPath, bool& isIdentical)
	{
		isIdentical = false;
		auto& resolver = ContentResolver::Get();
		String cacheEpisodes = NormalizePath(fs::CombinePath(resolver.GetCachePath(), "Episodes"_s));
		if (cacheEpisodes.empty() || !NormalizePath(cachedPath).hasPrefix(cacheEpisodes)) {
			return {};
		}
		String original = fs::FindPathCaseInsensitive(fs::CombinePath(resolver.GetSourcePath(), fs::GetFileName(cachedPath)));
		if (original.empty() || !fs::IsReadableFile(original)) {
			return {};
		}

		auto s1 = fs::Open(cachedPath, FileAccess::Read);
		auto s2 = fs::Open(original, FileAccess::Read);
		if (s1->IsValid() && s2->IsValid() && s1->GetSize() == s2->GetSize()) {
			char buffer1[4096], buffer2[4096];
			isIdentical = true;
			for (std::int64_t left = s1->GetSize(); left > 0 && isIdentical;) {
				std::int32_t chunk = std::int32_t(std::min<std::int64_t>(left, sizeof(buffer1)));
				isIdentical = (s1->Read(buffer1, chunk) == chunk && s2->Read(buffer2, chunk) == chunk && std::memcmp(buffer1, buffer2, chunk) == 0);
				left -= chunk;
			}
		}
		return original;
	}

#if defined(WITH_ANGELSCRIPT_HOT_RELOAD)
	String LevelScriptLoader::OnFindOriginalFile(StringView absolutePath)
	{
		if (!CanHotReload()) {
			return {};
		}
		// A copy that differs from its original was converted from another version, it's left alone
		bool isIdentical;
		String original = FindOriginalScript(absolutePath, isIdentical);
		return (isIdentical ? original : String());
	}
#endif

	void LevelScriptLoader::OnBeforeScriptCall()
	{
		ScriptPhaseTimer timer(ScriptPhase::Sync);
		// The script sees the objects as they are now
		SyncObjectsFromActors();
		if (_recordsObjectDraws) {
			// What the behaviors of the objects changed since the last call, the clients don't run them
			PushWeather(true);
		}
		PullWeather();
		BeginPlayerStateReport();
	}

	void LevelScriptLoader::PullWeather(bool force)
	{
		if (!force && _levelHandler->_weatherType == _appliedWeather && _levelHandler->_weatherIntensity == _appliedWeatherIntensity) {
			return;
		}
		_appliedWeather = _levelHandler->_weatherType;
		_appliedWeatherIntensity = _levelHandler->_weatherIntensity;
		snowing = IsWeatherActive(_appliedWeather);
		snowingIntensity = _appliedWeatherIntensity;
		// The type and outdoors-only are kept while nothing falls (WeatherType::Inactive), as JJ2+ keeps them; weather
		// stopped without them leaves what the script has
		WeatherType weatherKind = GetWeatherKind(_appliedWeather);
		if (weatherKind != WeatherType::None) {
			snowingOutdoors = ((_appliedWeather & WeatherType::OutdoorsOnly) == WeatherType::OutdoorsOnly);
			snowingType = std::int32_t(weatherKind) - 1;
		} else if (force) {
			snowingOutdoors = false;
			snowingType = 0;
		}
	}

	bool LevelScriptLoader::OwnsWeather() const
	{
		return (GetContextType() == ScriptContextType::Legacy);
	}

	void LevelScriptLoader::OnAfterScriptCall()
	{
		ScriptPhaseTimer timer(ScriptPhase::Sync);
		// The objects and the players get what the script changed of them
		SyncObjectsToActors();
		for (auto& store : _playerBackingStore) {
			store.second->ApplyScriptFields();
		}
		EndPlayerStateReport();
		// Any echo makes the sounds of the level echo (caves)
		float echo = (levelEcho > 0 ? 1.0f : 0.0f);
		if (_levelHandler->GetSfxEcho() != echo) {
			_levelHandler->SetSfxEcho(echo);
		}
		// The sprites of the game show what the script changed of the animations
		if (_animTables != nullptr) {
			_animTables->Flush();
		}
		PushWeather(_inRemoteCallback);
	}

	void LevelScriptLoader::PushWeather(bool forClients)
	{
		// The weather as the script set it, SNOWING::Type is one less than WeatherType
		WeatherType weather = WeatherType::None;
		if (snowingType >= 0 && snowingType <= 3) {
			weather = WeatherType(snowingType + 1);
			if (snowingOutdoors) {
				weather |= WeatherType::OutdoorsOnly;
			}
			if (!snowing) {
				weather |= WeatherType::Inactive;
			}
		}
		if (weather != _appliedWeather || snowingIntensity != _appliedWeatherIntensity) {
			_appliedWeather = weather;
			_appliedWeatherIntensity = snowingIntensity;
			if (forClients) {
				_levelHandler->SetWeather(weather, snowingIntensity);
			} else {
				_levelHandler->LevelHandler::SetWeather(weather, snowingIntensity);
			}
		}
	}

	LevelScriptLoader::StandInScope::StandInScope(LevelScriptLoader* owner, const jjPLAYER* player, bool everyone)
		: _owner(owner->_recordsObjectDraws ? owner : nullptr), _previousPlayer(owner->_standInPlayer), _previousEveryone(owner->_standsInForEveryone)
	{
		if (_owner != nullptr) {
			Actors::Player* actor = (player != nullptr ? player->_player : nullptr);
			owner->_standInPlayer = (actor != nullptr && !owner->IsLocalPlayer(actor) ? actor : nullptr);
			owner->_standsInForEveryone = everyone;
			Refresh();
		}
	}

	LevelScriptLoader::StandInScope::~StandInScope()
	{
		if (_owner != nullptr) {
			_owner->_standInPlayer = _previousPlayer;
			_owner->_standsInForEveryone = _previousEveryone;
			Refresh();
		}
	}

	void LevelScriptLoader::StandInScope::Refresh()
	{
		// Also the handles a script took before
		for (auto& store : _owner->_playerBackingStore) {
			if (Actors::Player* actor = store.second->_player) {
				store.second->isLocal = (store.second->_isOfThisMachine || _owner->StandsInFor(actor));
			}
		}
	}

	Actors::Player* LevelScriptLoader::FindNearestPlayer(Vector2f pos) const
	{
		Actors::Player* nearest = nullptr;
		float nearestDistance = FLT_MAX;
		for (auto* player : _levelHandler->_players) {
			if (player->GetHealth() <= 0 || player->GetPlayerType() == PlayerType::Spectate) {
				continue;
			}
			float distance = (player->GetPos() - pos).SqrLength();
			if (nearestDistance > distance) {
				nearestDistance = distance;
				nearest = player;
			}
		}
		return nearest;
	}

	void LevelScriptLoader::OnLevelLoad()
	{
		// jjTileCount, which initializers of global variables may read already, grows by jjTilesFromTileset()
		if (auto tileMap = _levelHandler->TileMap()) {
			numberOfTiles = std::uint32_t(tileMap->GetLoadedTileCount());
		}
		UpdateViewSize();
		UpdateGameMode();
		// The behaviors of objects run only on the server of an online game, the clients draw what they drew
		_recordsObjectDraws = (_levelHandler->IsServer() && !_levelHandler->IsLocalSession());
		_reportsPlayerState = IsScriptOfServer();

		// The weather of the level, scripts start and stop it by these
		PullWeather(true);
		ApplyLevelSettings();

		// Scenery is a part of its tile, it has an object only where a script drives it (see Legacy::ScriptSceneryObject),
		// a script can still register a spawner of its own over this one
		for (EventType type : { EventType::SceneryDestruct, EventType::SceneryDestructButtstomp, EventType::SceneryDestructSpeed, EventType::SceneryCollapse,
			EventType::TriggerArea }) {
			_levelHandler->EventSpawner()->RegisterSpawnable(type, SpawnSceneryObject);
		}
		_levelHandler->EventSpawner()->RegisterSpawnable(EventType::PassthroughEvent, SpawnPassthroughObject);
		// The game has nothing of this one either
		_levelHandler->EventSpawner()->RegisterSpawnable(EventType::EnemyBeeSwarm, SpawnPassthroughObject);

		// The events of a saved level are restored already, what onLevelLoad() put there could be collected since then
		_isLevelRestored = !_levelHandler->_pendingScriptRestore.State.empty();

		// See the constructor, a variable whose initializer fails is left at its default, as AngelScript leaves it
		{
			OnBeforeScriptCall();
			asIScriptContext* ctx = GetEngine()->RequestContext();
			for (const ScriptModule& module : _modules) {
				if (module.Module != nullptr && module.Module->ResetGlobalVars(ctx) < 0) {
					LOGE("Cannot initialize all global variables of {}", module.Mutator.Name.empty() ? "the script"_s : StringView(module.Mutator.Name));
				}
			}
			GetEngine()->ReturnContext(ctx);
			OnAfterScriptCall();
		}

		CallModules("void onLevelLoad()", [](asIScriptContext*) {}, [](asIScriptContext*) {});

		if (_isLevelRestored) {
			_isLevelRestored = false;
			if (Events::EventMap* eventMap = _levelHandler->EventMap()) {
				std::int32_t width = eventMap->GetSize().X;
				for (auto& [position, tile] : _restoredEvents) {
					std::int32_t x = position % width, y = position / width;
					eventMap->StoreTileEvent(x, y, tile.Type, tile.Flags, tile.Params);
					if (tile.IsActive) {
						eventMap->Activate(x, y);
					} else {
						eventMap->Deactivate(x, y);
					}
				}
			}
			_restoredEvents.clear();
		}

		// The scenery is activated by the templates as they are now, see RefreshSceneryObjects()
		_sceneryObjectsMask = GetSceneryObjectsMask();
		_levelLoadDone = true;
		SetTimeLimit(CallTimeLimitSecs);
		if (_animTables != nullptr) {
			_animTables->TrackChanges();
		}
	}

	void LevelScriptLoader::OnLevelBegin()
	{
		if (_levelBeginDone) {
			return;
		}
		_levelBeginDone = true;

		CreateTeamBases();

		// Some scripts prepare here what others do in onLevelLoad()
		SetTimeLimit(LoadTimeLimitSecs);
		CallModules("void onLevelBegin()", [](asIScriptContext*) {}, [](asIScriptContext*) {});
		SetTimeLimit(CallTimeLimitSecs);
	}

	void LevelScriptLoader::OnLevelResumed()
	{
		if (!_levelBeginDone) {
			// None of the ticks before run
			_onLevelUpdateLastFrame = GetGameTick();
			_scriptTick = _onLevelUpdateLastFrame - 1;
			OnLevelBegin();
		}
	}

	void LevelScriptLoader::OnReplacing()
	{
		if (_animTables != nullptr) {
			_animTables->RestoreNativeGraphics();
		}
	}

	void LevelScriptLoader::OnLevelReload()
	{
		// The level went back to a checkpoint, but not what scripts wrote to it - the boss is to be activated again
		ReapplyEventWrites();
		_bossAreaActivated = false;
		// JJ2+ starts the objects again, those scripts made are gone (scripts make them again then)
		DeleteObjectsOfScripts();
		CallLevelReload();
	}

	void LevelScriptLoader::OnRoundStarting()
	{
		if (auto* eventMap = _levelHandler->EventMap()) {
			Vector2i size = eventMap->GetSize();
			for (auto& [position, write] : _eventWrites) {
				eventMap->StoreTileEvent(position % size.X, position / size.X, write.Type, write.Flags, write.Params);
				if (write.IsActive) {
					eventMap->Activate(position % size.X, position / size.X);
				}
			}
		}
		for (auto& [triggerId, state] : _triggerWrites) {
			_levelHandler->SetTrigger(triggerId, state);
		}
	}

	bool LevelScriptLoader::IsObjectOfScript(const Actors::ActorBase* actor) const
	{
		auto it = _objectIdsByActor.find(const_cast<Actors::ActorBase*>(actor));
		if (it == _objectIdsByActor.end()) {
			return false;
		}
		const ObjectSlot& slot = _objectSlots[it->second];
		return (slot.ActorKey == actor && (slot.CreatedByScript || (slot.Object != nullptr && slot.Object->_host != nullptr)));
	}

	void LevelScriptLoader::OnLocalLevelReload()
	{
		// The objects are the server's, only what this machine shows goes back (layers, music, the fight with the boss)
		_bossAreaActivated = false;
		CallLevelReload();
	}

	bool LevelScriptLoader::IsInBossFight(Actors::Player* player) const
	{
		auto it = _playerBackingStore.find(player->GetPlayerIndex());
		return (it != _playerBackingStore.end() && it->second->bossActive);
	}

	void LevelScriptLoader::CallLevelReload()
	{
		CallModules("void onLevelReload()", [](asIScriptContext*) {}, [](asIScriptContext*) {});
	}

	bool LevelScriptLoader::OnLocalChat(StringView text)
	{
		// Not for what a script says itself (jjChat())
		if (GetContextType() != ScriptContextType::Legacy || _sendingScriptChat) {
			return false;
		}

		// A message to everyone, CHAT::NORMAL
		String message;
		bool handled = false;
		CallModules("bool onLocalChat(string &in, CHAT::Type)", [&](asIScriptContext* ctx) {
			// Every module gets it as it was written
			message = text;
			ctx->SetArgObject(0, &message);
			ctx->SetArgDWord(1, 0);
		}, [&](asIScriptContext* ctx) {
			handled |= (ctx->GetReturnByte() != 0);
		});
		return handled;
	}

	void LevelScriptLoader::OnChat(std::int32_t clientID, StringView text)
	{
		if (GetContextType() != ScriptContextType::Legacy) {
			return;
		}

		// A message to everyone, CHAT::NORMAL
		String message;
		CallModules("void onChat(int, string &in, CHAT::Type)", [&](asIScriptContext* ctx) {
			message = text;
			ctx->SetArgDWord(0, std::uint32_t(clientID));
			ctx->SetArgObject(1, &message);
			ctx->SetArgDWord(2, 0);
		}, [](asIScriptContext*) {});
	}

	void LevelScriptLoader::OnReceivePacket(std::int32_t fromClientID, std::uint32_t moduleID, ArrayView<const std::uint8_t> data)
	{
		if (GetContextType() != ScriptContextType::Legacy) {
			return;
		}
		const ScriptModule* module = nullptr;
		for (std::size_t i = 0; i < _modules.size(); i++) {
			if (moduleID == (i == 0 ? 0 : _modules[i].Mutator.ID)) {
				module = &_modules[i];
				break;
			}
		}
		asIScriptFunction* func = (module != nullptr && module->Module != nullptr ? module->Module->GetFunctionByDecl("void onReceive(jjSTREAM &in, int)") : nullptr);
		if (func == nullptr) {
			return;
		}

		Legacy::jjSTREAM* stream = Legacy::jjSTREAM::Create();
		stream->AppendData(data);

		OnBeforeScriptCall();
		asIScriptContext* ctx = GetEngine()->RequestContext();
		ctx->Prepare(func);
		ctx->SetArgAddress(0, stream);
		ctx->SetArgDWord(1, std::uint32_t(fromClientID));
		if (ctx->Execute() == asEXECUTION_EXCEPTION) {
			LogException(ctx);
		}
		GetEngine()->ReturnContext(ctx);
		OnAfterScriptCall();
		stream->Release();
	}

	bool LevelScriptLoader::OnCheat(StringView cheat)
	{
		if (GetContextType() != ScriptContextType::Legacy) {
			return false;
		}

		String text;
		bool handled = false;
		CallModules("bool onCheat(string &in)", [&](asIScriptContext* ctx) {
			text = cheat;
			ctx->SetArgObject(0, &text);
		}, [&](asIScriptContext* ctx) {
			handled |= (ctx->GetReturnByte() != 0);
		});
		return handled;
	}

	bool LevelScriptLoader::IsDrawingHud() const
	{
		return _drawingHud;
	}

	float LevelScriptLoader::GetHudScale() const
	{
		Vector2i viewSize = _levelHandler->GetViewSize();
		Vector2i sceneSize = _levelHandler->GetSceneViewSize();
		return (viewSize.X > 0 && sceneSize.X > 0 ? float(viewSize.X) / float(sceneSize.X) : 1.0f);
	}

	void LevelScriptLoader::UpdateViewSize()
	{
		// The HUD callbacks set them for the view they draw, a script without any reads them too; before the views are
		// made, they're of the size the game is made for. Always in the pixels of the level, see GetHudScale().
		Vector2i viewSize = Vector2i(_levelHandler->_gameArea.W, _levelHandler->_gameArea.H);
		if (viewSize.X <= 0 || viewSize.Y <= 0) {
			viewSize = Vector2i(LevelHandler::DefaultWidth, LevelHandler::DefaultHeight);
		}
		Vector2i subscreenSize = viewSize;
		if (!_levelHandler->_assignedViewports.empty()) {
			// The view of the first player, there's no other one without splitscreen
			Rectf bounds = _levelHandler->_assignedViewports[0]->GetBounds();
			if (bounds.W >= 1.0f && bounds.H >= 1.0f) {
				subscreenSize = Vector2i(std::int32_t(bounds.W), std::int32_t(bounds.H));
			}
		}

		realVideoW = viewSize.X;
		realVideoH = viewSize.Y;
		subVideoW = subscreenSize.X;
		subVideoH = subscreenSize.Y;
		checkedMaxSubVideoWidth = (_maxResolution.X > 0 ? _maxResolution.X : subscreenSize.X);
		checkedMaxSubVideoHeight = (_maxResolution.Y > 0 ? _maxResolution.Y : subscreenSize.Y);
	}

	float LevelScriptLoader::GetTickLagFrames() const
	{
		// Not in a behavior of an object, JJ2+ moves the players before the objects
		if (!_inLevelTick || _objectBehaviorDepth > 0) {
			return 0.0f;
		}
		// The tick began this long before the frame its callbacks run at the start of, a slow frame runs a few at once
		float tickStart = float(_onLevelUpdateLastFrame - 1) * (60.0f / 70.0f);
		return std::clamp(_levelHandler->_elapsedFrames + _rolledBackFrames - tickStart, 0.0f, MaxTickLagFrames);
	}

	std::int32_t LevelScriptLoader::GetGameTick() const
	{
		// The level goes back in time to a checkpoint when a player dies, the ticks of JJ2+ never do - the scripts would
		// stop until the time caught up again
		float elapsedFrames = _levelHandler->_elapsedFrames;
		// The time of a client can go back a bit too, to the time of its server
		if (elapsedFrames < _lastElapsedFrames && !_reportsPlayerState) {
			_rolledBackFrames += _lastElapsedFrames - elapsedFrames;
		}
		_lastElapsedFrames = elapsedFrames;

		// It should update at 70 FPS instead of 60 FPS, the first tick is 1 as in JJ2 (scripts start things in it). The time of
		// a server can be anything.
		constexpr float MaxTick = 1 << 30;
		return (std::int32_t)std::min((elapsedFrames + _rolledBackFrames) * (70.0f / 60.0f), MaxTick) + 1;
	}

	void LevelScriptLoader::OnLevelUpdate(float timeMult)
	{
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD)
		CheckHotReload();
#endif
		// What the script drew in the level lasts until it updates again, in the next tick - a frame without one draws it
		// again, the objects draw only in ticks too (see Legacy::ScriptObjectHost::OnUpdate())
		std::int32_t currentTick = GetGameTick();
		float clock = _levelHandler->_elapsedFrames + _rolledBackFrames;
		for (auto& store : _playerBackingStore) {
			store.second->BeginFrameTicks(clock);
			store.second->ApplyPendingSpeed(currentTick);
			store.second->UpdateLaps(currentTick);
			store.second->TrackMoves(currentTick);
		}
		if (_pendingBossActivation) {
			// See OnActorAdded(), nothing happens if a boss is active already
			_pendingBossActivation = false;
			auto players = _levelHandler->GetPlayers();
			_levelHandler->BroadcastTriggeredEvent(players.empty() ? nullptr : players[0], EventType::AreaActivateBoss, nullptr);
		}
		// Frames of JJ2+ are its ticks, scripts time what they draw by it (blinking, animations)
		renderFrame = currentTick;
		if (_worldCanvas != nullptr && _canvasClearTick != currentTick) {
			_worldCanvas->Clear();
			_canvasClearTick = currentTick;
		}
		// What the scripts of the server drew for the objects, where they are in this frame
		if (!_remoteObjectDraws.empty() || _remoteCanvas != nullptr) {
			AddRemoteObjectDraws();
		}
		// The weather a level starts (an event of weather) also without a callback of the script in each tick
		PullWeather();
		if (_particles != nullptr || (snowing && OwnsWeather())) {
			UpdateParticles(currentTick);
		}
		// A slow frame runs a few ticks of the objects at once, the age in ticks says nothing then
		if (!_loopedSamples.empty()) {
			StopUnusedLoopedSamples(_loopCheckTick);
		}
		_previousFrameTick = _loopCheckTick;
		_loopCheckTick = currentTick;
		ApplyViewChanges(true);
		UpdateViewSize();
		UpdateGameMode();
		RefreshSceneryObjects();
		UpdateWaterLevel(currentTick);

		if (_layerCanvas == nullptr && !ContentResolver::Get().IsHeadless() &&
			std::any_of(_modules.begin(), _modules.end(), [](const ScriptModule& module) {
				return std::any_of(std::begin(module.OnDrawLayer), std::end(module.OnDrawLayer), [](asIScriptFunction* f) { return f != nullptr; });
			})) {
			_layerCanvas = std::make_unique<Legacy::ScriptLayerCanvas>(this);
			_layerCanvas->OrderedDraws = true;
			_layerCanvas->SetParent(_levelHandler->_rootNode.get());
		}

		switch (GetContextType()) {
			case ScriptContextType::Legacy: {
				if DEATH_UNLIKELY(!_levelBeginDone) {
					if (_reportsPlayerState) {
						// The level of a client begins with its player, the script waits for it
						_onLevelUpdateLastFrame = currentTick + 1;
						_scriptTick = currentTick;
						break;
					}
					// A server without any player yet
					OnLevelBegin();
				}

				bool hasPlayer = false, hasPlayerInput = false, hasPlayerDraw = false, hasLevelUpdate = false;
				for (const ScriptModule& module : _modules) {
					hasPlayer |= (module.OnPlayer != nullptr);
					hasPlayerInput |= (module.OnPlayerInput != nullptr);
					hasPlayerDraw |= (module.OnPlayerDraw != nullptr);
					hasLevelUpdate |= (module.OnLevelUpdate != nullptr);
				}

				if (!hasLevelUpdate && !hasPlayer && !hasPlayerInput && !hasPlayerDraw) {
					// jjGameTicks, as the ticks would have run; the sprites show what behaviors of objects changed of the
					// animations as after onMain(), a script may have no other callback (plusPixelMapEx)
					bool newTick = (_onLevelUpdateLastFrame <= currentTick);
					_onLevelUpdateLastFrame = currentTick + 1;
					_scriptTick = currentTick;
					if (_firstTick < 0) {
						_firstTick = currentTick;
					}
					if (newTick) {
						// The crates that broke and the objects that swapped wait for it, as before a callback
						ScriptPhaseTimer timer(ScriptPhase::Sync);
						SyncObjectsFromActors();
					}
					if (newTick && _animTables != nullptr) {
						_animTables->Flush();
					}
					if (newTick) {
						DrawPlayersInSpriteMode();
					}
					break;
				}
				if (_onLevelUpdateLastFrame > currentTick) {
					// No tick in this frame, the objects don't need to be synced either, the controls stay as the last
					// tick left them
					for (std::int32_t i = 0; i < ControlScheme::MaxSupportedPlayers; i++) {
						ApplyInputOverrides(i);
					}
					break;
				}

				// Legacy context requires fixed frame count per second
				OnBeforeScriptCall();
				asIScriptContext* ctx = GetEngine()->RequestContext();

				std::int32_t currentFrame = currentTick;
				// A client goes by the time of its server, one that joined later doesn't run everything it missed
				constexpr std::int32_t MaxTicksMissed = 70;
				if (_reportsPlayerState && currentFrame - _onLevelUpdateLastFrame > MaxTicksMissed) {
					_onLevelUpdateLastFrame = currentFrame;
				}
				// A speed a function of the script gave a player (a spring) moves it from the start of the tick too
				auto catchUpSpeeds = [this]() {
					for (auto& store : _playerBackingStore) {
						store.second->CatchUpSpeedChanges();
					}
				};
				// Only a client of an online game can be more ticks behind, it goes by the time of its server. Ticks that take longer
				// than they last can't be caught up, every frame would have more of them than the one before.
				constexpr std::int32_t MaxTicksBehind = 4;
				constexpr float MinCatchUpMs = 250.0f, MaxCatchUpMs = 1000.0f, TickMs = 1000.0f / 70.0f;
				std::int32_t firstTick = _onLevelUpdateLastFrame;
				if (_firstTick < 0) {
					_firstTick = firstTick;
				}
				TimeStamp startTime = TimeStamp::Now();
				_inLevelTick = true;
				while (_onLevelUpdateLastFrame <= currentFrame) {
					if DEATH_UNLIKELY(currentFrame - _onLevelUpdateLastFrame >= MaxTicksBehind) {
						float elapsedMs = startTime.GetMillisecondsSince();
						if (elapsedMs > MaxCatchUpMs || (elapsedMs > MinCatchUpMs && elapsedMs > (_onLevelUpdateLastFrame - firstTick) * TickMs)) {
							// The script goes on with the current one
							_onLevelUpdateLastFrame = currentFrame;
						}
					}
					_scriptTick = _onLevelUpdateLastFrame;
					if (_onLevelUpdateLastFrame > firstTick && _worldCanvas != nullptr) {
						// A frame of JJ2+ is a tick, only what the last one drew is seen
						_worldCanvas->Clear();
					}
					// More ticks in a slow frame aren't one long call
					RestartTimeLimit();
					// The scripts decide again in each tick
					std::fill(std::begin(_inputOverrideMask), std::end(_inputOverrideMask), 0);
					for (auto& store : _playerBackingStore) {
						store.second->BeginTick();
					}
					// Every callback of all modules first, then the next one
					auto callForLocalPlayers = [this, ctx](asIScriptFunction* func, bool isInput) {
						for (auto* player : _levelHandler->_players) {
							// Only the players of this machine, their localPlayerID indexes arrays of jjLocalPlayerCount
							if (!IsLocalPlayer(player)) {
								continue;
							}
							// JJ2+ doesn't ask a player with a keyboard for the input while the player is writing in the chat, scripts rely
							// on it (a minimap with a key to hide it)
							if (isInput && _levelHandler->IsPlayerWriting(player)) {
								continue;
							}
							ctx->Prepare(func);

							jjPLAYER* p = GetPlayerBackingStore(player);
							if (func->GetParamCount() > 0) {
								ctx->SetArgObject(0, p);
							}

							_localPlayerHookDepth++;
							std::int32_t r;
							{
								HookPlayerScope hookPlayer(this, p);
								r = ctx->Execute();
							}
							_localPlayerHookDepth--;
							if (r == asEXECUTION_EXCEPTION) {
								LogException(ctx);
							}
						}
					};
					if (hasPlayerInput) {
						for (const ScriptModule& module : _modules) {
							if (module.OnPlayerInput != nullptr) {
								callForLocalPlayers(module.OnPlayerInput, true);
							}
						}
						catchUpSpeeds();
					}
					if (hasPlayer) {
						for (const ScriptModule& module : _modules) {
							if (module.OnPlayer != nullptr) {
								callForLocalPlayers(module.OnPlayer, false);
							}
						}
						catchUpSpeeds();
						// The players swim by the water as onPlayer() left it, the objects of the tick come after them in JJ2+
						_levelHandler->_playerWaterLevel = _levelHandler->_waterLevel;
						_levelHandler->_playerWaterLevelSet = true;
					}
					// After the players, as in JJ2+
					if (hasLevelUpdate) {
						for (const ScriptModule& module : _modules) {
							if (module.OnLevelUpdate == nullptr) {
								continue;
							}
							ctx->Prepare(module.OnLevelUpdate);
							if (ctx->Execute() == asEXECUTION_EXCEPTION) {
								LogException(ctx);
							}
						}
						catchUpSpeeds();
					}
					if (hasPlayerDraw) {
						// What the script draws with a player (a shadow), the player is drawn as
						// it is whatever the script changes of it
						auto drawPlayer = [&](jjPLAYER* p, Actors::ActorBase* actor, bool onAirboard) {
							Legacy::jjPLAYERDRAW& draw = *_hookPlayerDraw;
							draw = {};
							draw.name = draw.sprite = draw.sugarRush = draw.gunFlash = draw.invincibility = draw.trail = true;
							draw.morphingExplosions = true;
							// Only on an airboard, scripts tell one by it
							draw.airboardBouncingMotion = draw.airboardPuff = onAirboard;
							draw.spriteMode = std::int32_t(p->get_spriteMode());
							draw.spriteParam = p->get_spriteParam();
							draw.layer = 4;
							draw.curFrame = p->get_curFrame();
							// The sign is the side the player faces, as in JJ2+ (scripts set 1 for "direction")
							draw.xScale = (actor->IsFacingLeft() ? -1.0f : 1.0f);
							draw.yScale = 1.0f;
							draw.lightType = std::int32_t(p->get_lightType());
							draw.light = p->get_light();
							draw._player = p;
							std::int32_t shield = p->get_shieldType();
							draw._shields = (shield > 0 && shield < 32 ? (1u << shield) : 0u);
							const Legacy::jjPLAYERDRAW original = draw;

							// The next module sees what the previous one changed
							for (const ScriptModule& module : _modules) {
								if (module.OnPlayerDraw == nullptr) {
									continue;
								}
								ctx->Prepare(module.OnPlayerDraw);
								ctx->SetArgAddress(0, &draw);
								if (ctx->Execute() == asEXECUTION_EXCEPTION) {
									LogException(ctx);
								}
							}

							// Another frame, offset, scale, angle or mode the script gave the player is drawn here in place of the
							// player until the next tick (trapezes and burgers), the player isn't drawn without a sprite
							p->ApplyPlayerDraw(draw, original);
							bool replaced = (draw.curFrame != original.curFrame || draw.xOffset != original.xOffset ||
								draw.yOffset != original.yOffset || draw.xScale != original.xScale || draw.yScale != original.yScale ||
								draw.angle != original.angle || draw.spriteMode != original.spriteMode || draw.spriteParam != original.spriteParam ||
								draw.layer != original.layer);
							p->SetDrawnByScript(!draw.sprite || replaced);
							if (draw.sprite && replaced && !ContentResolver::Get().IsHeadless()) {
								std::int32_t cell = 0;
								if (auto* graphics = GetAnimationTables().ResolveFrame(draw.curFrame, cell)) {
									// SPRITE::PLAYER unless the script changed it, so in the colors of the fur of the player as it draws itself
									std::uint32_t mode = std::uint32_t(draw.spriteMode);
									Legacy::ScriptWorldCanvas::SpriteDraw sprite = { graphics, cell, draw.xOffset, draw.yOffset, 1, draw.xScale, draw.yScale,
										draw.angle, mode, draw.spriteParam, GetLayerDrawZ(std::int8_t(draw.layer)), GetSpritePaletteOffset(mode, draw.spriteParam), actor };
									GetWorldCanvas().AddSprite(sprite);
								}
							}
						};
						for (auto* player : _levelHandler->_players) {
							drawPlayer(GetPlayerBackingStore(player), player, player->GetModifier() == Actors::Player::Modifier::Airboard);
						}
#if defined(WITH_MULTIPLAYER)
						// Those of other machines on a client, whose actors are none of the above
						if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler)) {
							SmallVector<std::uint32_t, 32> remotePlayers;
							for (auto& [playerIndex, info] : mpHandler->_playerNames) {
								if (mpHandler->GetRemotePlayerActor(playerIndex) != nullptr) {
									remotePlayers.push_back(playerIndex);
								}
							}
							for (std::uint32_t playerIndex : remotePlayers) {
								if (jjPLAYER* p = GetPlayerBackingStore(std::int32_t(playerIndex))) {
									drawPlayer(p, mpHandler->GetRemotePlayerActor(playerIndex), false);
								}
							}
						}
#endif
					}
					_onLevelUpdateLastFrame++;
				}
				_inLevelTick = false;
				for (auto& store : _playerBackingStore) {
					store.second->EndFrameTicks();
				}

				GetEngine()->ReturnContext(ctx);
				OnAfterScriptCall();
				DrawPlayersInSpriteMode();
				break;
			}
			case ScriptContextType::Standard: {
				_onLevelUpdateLastFrame = (int32_t)_levelHandler->_elapsedFrames;
				for (ScriptModule& module : _modules) {
					if (module.OnLevelUpdate == nullptr) {
						continue;
					}

					// Standard context supports floating frame rate
					OnBeforeScriptCall();
					asIScriptContext* ctx = GetEngine()->RequestContext();

					ctx->Prepare(module.OnLevelUpdate);
					ctx->SetArgFloat(0, timeMult);
					std::int32_t r = ctx->Execute();
					if (r == asEXECUTION_EXCEPTION) {
						LogException(ctx);
						// Don't call the method again if an exception occurs
						module.OnLevelUpdate = nullptr;
					}

					GetEngine()->ReturnContext(ctx);
					OnAfterScriptCall();
				}
				break;
			}
		}

		if (_particlesDrawPending) {
			_particlesDrawPending = false;
			DrawParticles();
		}

		for (auto* player : _levelHandler->_players) {
			auto it = _playerBackingStore.find(player->GetPlayerIndex());
			if (it != _playerBackingStore.end()) {
				if (it->second->_timerState == 1) { // STARTED
					it->second->_timerLeft -= timeMult;
					if (it->second->_timerLeft <= 0.0f) {
						it->second->_timerState = 0; // STOPPED
						asIScriptFunction* func = (asIScriptFunction*)it->second->_timerCallback;
						if (func == nullptr) {
							// Of the module that started the timer
							const ScriptModule& module = _modules[std::min<std::size_t>(it->second->_timerModule, _modules.size() - 1)];
							func = (module.Module != nullptr ? module.Module->GetFunctionByName("onPlayerTimerEnd") : nullptr);
							if (func == nullptr) {
								continue;
							}
						}

						OnBeforeScriptCall();
						asIScriptContext* ctx = GetEngine()->RequestContext();

						ctx->Prepare(func);

						jjPLAYER* p = GetPlayerBackingStore(player);
						int typeId = 0;
						if (func->GetParam(0, &typeId) >= 0) {
							if ((typeId & (asTYPEID_OBJHANDLE | asTYPEID_APPOBJECT)) == (asTYPEID_OBJHANDLE | asTYPEID_APPOBJECT)) {
								asITypeInfo* typeInfo = GetEngine()->GetTypeInfoById(typeId);
								if (typeInfo->GetName() == "jjPLAYER"_s) {
									ctx->SetArgObject(0, p);
								}
							}
						}

						HookPlayerScope hookPlayer(this, p);
						std::int32_t r = ctx->Execute();
						if (r == asEXECUTION_EXCEPTION) {
							LogException(ctx);
						}

						GetEngine()->ReturnContext(ctx);
						OnAfterScriptCall();
					}
				}
			}
		}

		// Push any script-modified jjLAYER properties into the engine layer descriptions (no-op if no jjLayers accessed)
		SyncLayerProperties();
		// jjWaterInteraction and jjWaterLighting are plain properties, scripts change them at any time
		_levelHandler->_waterInteraction = (waterInteraction == Legacy::waterInteraction_LOWGRAVITY ? WaterInteraction::LowGravity : WaterInteraction::Swim);
		_levelHandler->_waterLighting = (waterLightMode == LegacyWaterLightingGlobal ? Formats::LevelSettingsChunk::WaterLighting::Global
			: (waterLightMode == LegacyWaterLightingLagunicus ? Formats::LevelSettingsChunk::WaterLighting::Depth : Formats::LevelSettingsChunk::WaterLighting::None));
		_levelHandler->_waterFullLight = (GetContextType() == ScriptContextType::Legacy);
		// The garbage of the scripts once per tick
		RunGarbageCollectionStep(currentTick);
	}

	void LevelScriptLoader::ApplyLevelSettings()
	{
		using Formats::LevelSettingsChunk;

		// The level handler applied them already, the script reads them as JJ2+ has them
		const LevelSettingsChunk::Settings& settings = _levelHandler->_levelSettings;
		warpsTransmuteCoins = settings.WarpsTransmuteCoins;
		delayGeneratedCrateOrigins = settings.DelayGeneratedCrateOrigins;
		switch (settings.Movement) {
			case LevelSettingsChunk::WaterMovement::Swim: waterInteraction = Legacy::waterInteraction_SWIM; break;
			case LevelSettingsChunk::WaterMovement::LowGravity: waterInteraction = Legacy::waterInteraction_LOWGRAVITY; break;
			default: waterInteraction = Legacy::waterInteraction_POSITIONBASED; break;
		}
		switch (settings.Lighting) {
			case LevelSettingsChunk::WaterLighting::Global: waterLightMode = LegacyWaterLightingGlobal; break;
			case LevelSettingsChunk::WaterLighting::Depth: waterLightMode = LegacyWaterLightingLagunicus; break;
			default: waterLightMode = LegacyWaterLightingNone; break;
		}
		// The number of the layer in the original game, 1 in front of all of them, a number of no layer hides the water
		if (settings.WaterLayer == LevelSettingsChunk::WaterHidden) {
			_waterLayer = -1;
		} else if (settings.WaterLayer == LevelSettingsChunk::WaterInFront) {
			_waterLayer = 1;
		} else {
			auto* tileMap = _levelHandler->TileMap();
			std::uint8_t number = (tileMap != nullptr ? tileMap->GetLayerOriginalNumber(settings.WaterLayer) : 0);
			_waterLayer = (number != 0 ? number : 1);
		}
	}

	void LevelScriptLoader::SetWaterColors(const Vector3f& top, const Vector3f& bottom)
	{
		_levelHandler->_waterColorTop = top;
		_levelHandler->_waterColorBottom = bottom;
	}

	void LevelScriptLoader::OnLevelCallback(Actors::ActorBase* initiator, uint8_t* eventParams)
	{
		std::uint32_t callbackId = eventParams[0];
		if (!_enabledCallbacks[callbackId]) {
			return;
		}

		auto* initiatingPlayer = runtime_cast<Actors::Player>(initiator);
		if (!_playerSandboxes.empty() && initiatingPlayer != nullptr) {
			auto it = _playerSandboxes.find(initiatingPlayer->GetPlayerIndex());
			if (it != _playerSandboxes.end()) {
				it->second->AddCallback(std::uint8_t(callbackId), eventParams[1]);
			}
		}

		// As in JJ2+, only the machine of the player calls it and tells what it did to the player. In cooperation the server
		// calls it too, doors are opened and bosses made for everyone there, so its client doesn't tell it then.
		bool isOfClient = (_recordsObjectDraws && initiatingPlayer != nullptr && !IsLocalPlayer(initiatingPlayer));
		bool isCooperation = ((isOfClient || _reportsPlayerState) && IsCooperation());
		if (isOfClient && !isCooperation) {
			return;
		}
		struct CallbackScope {
			LevelScriptLoader* Owner;
			~CallbackScope() {
				Owner->_inRemoteCallback = false;
				Owner->_discardsPlayerState = false;
			}
		};
		CallbackScope callbackScope = { this };
		_inRemoteCallback = isOfClient;
		_discardsPlayerState = (_reportsPlayerState && isCooperation);
		StandInScope standIn(this, isOfClient ? GetPlayerBackingStore(initiatingPlayer) : nullptr);
		HookPlayerScope hookPlayer(this, initiatingPlayer != nullptr ? GetPlayerBackingStore(initiatingPlayer) : nullptr);

		if (eventParams[2]) { // Vanish
			_enabledCallbacks.reset(callbackId);
		}

		char funcName[32];
		std::size_t length = formatInto(funcName, "onFunction{}", callbackId);
		funcName[length] = '\0';

		bool isFound = false;
		for (const ScriptModule& module : _modules) {
			asIScriptFunction* func = (module.Module != nullptr ? module.Module->GetFunctionByName(funcName) : nullptr);
			if (func == nullptr) {
				continue;
			}
			isFound = true;

			std::int32_t paramIdx = 0;
			int typeId = 0;
			bool takesPlayer = false;
			if (func->GetParam(paramIdx, &typeId) >= 0) {
				if ((typeId & (asTYPEID_OBJHANDLE | asTYPEID_APPOBJECT)) == (asTYPEID_OBJHANDLE | asTYPEID_APPOBJECT)) {
					takesPlayer = (GetEngine()->GetTypeInfoById(typeId)->GetName() == "jjPLAYER"_s);
					paramIdx++;
				}
			}
			if (takesPlayer && initiatingPlayer == nullptr) {
				// Player is required but wasn't provided
				continue;
			}

			OnBeforeScriptCall();
			asIScriptContext* ctx = GetEngine()->RequestContext();

			ctx->Prepare(func);
			if (takesPlayer) {
				ctx->SetArgObject(0, GetPlayerBackingStore(initiatingPlayer));
			}
			if (func->GetParam(paramIdx, &typeId) >= 0) {
				if (typeId == asTYPEID_BOOL || typeId == asTYPEID_INT8 || typeId == asTYPEID_UINT8) {
					// The first argument of a function without a player (onFunction1(bool))
					ctx->SetArgByte(paramIdx, eventParams[1]);
					paramIdx++;
				}
			}

			std::int32_t r = ctx->Execute();
			if (r == asEXECUTION_EXCEPTION) {
				LogException(ctx);
			}

			GetEngine()->ReturnContext(ctx);
			OnAfterScriptCall();
		}

		if (!isFound) {
			LOGW("Callback function \"{}\" was not found in the script", funcName);
		}
	}

	void LevelScriptLoader::OnContextRequested(asIScriptContext* ctx)
	{
		if (_activeSandbox != nullptr) {
			_activeSandbox->Attach(ctx);
		}
	}

	void LevelScriptLoader::OnContextReturned(asIScriptContext* ctx)
	{
		if (_activeSandbox != nullptr) {
			PlayerScriptSandbox::Detach(ctx);
		}
	}

	PlayerScriptSandbox* LevelScriptLoader::GetPlayerSandbox(Actors::Player* player, std::uint64_t ownerId)
	{
		if (_areSandboxesDisabled || GetContextType() != ScriptContextType::Legacy || !GetPlayerMoves().CanBeRepeated) {
			return nullptr;
		}
		ResetReloadedSandboxes();
		auto it = _playerSandboxes.find(player->GetPlayerIndex());
		if (it != _playerSandboxes.end() && it->second->GetOwnerId() == ownerId) {
			return it->second.get();
		}

		if (_sandboxBytecode.empty()) {
			_sandboxBytecode = SaveMainModule();
			if (_sandboxBytecode.empty()) {
				LOGW("[AC] Level script cannot be repeated for players");
				_areSandboxesDisabled = true;
				return nullptr;
			}
		}
		if (it != _playerSandboxes.end()) {
			_playerSandboxes.erase(it);
		}
		auto sandbox = std::make_unique<PlayerScriptSandbox>(this, ownerId, _sandboxBytecode, GetPlayerMoves().HasUnknownInputs);
		if (!sandbox->IsRunning()) {
			// Nothing of the player was used yet, so it would fail for everybody and every time
			_areSandboxesDisabled = true;
			return nullptr;
		}
		return _playerSandboxes.emplace(player->GetPlayerIndex(), Death::move(sandbox)).first->second.get();
	}

	void LevelScriptLoader::SetSandboxStart(std::uint64_t ownerId, std::int32_t firstTick, std::uint64_t nowMs)
	{
		if (_areSandboxesDisabled || GetContextType() != ScriptContextType::Legacy) {
			return;
		}
		ResetReloadedSandboxes();
		_sandboxStarts.try_emplace(ownerId, SandboxStart { firstTick, nowMs });
	}

	void LevelScriptLoader::ResetReloadedSandboxes()
	{
		if (_sandboxRevision != GetPlayerMovesRevision()) {
			_sandboxRevision = GetPlayerMovesRevision();
			_sandboxBytecode = {};
			_sandboxFrameMs = 0.0f;
			_playerSandboxes.clear();
			_sandboxStarts.clear();
		}
	}

	void LevelScriptLoader::UpdatePlayerSandboxes(std::uint64_t nowMs)
	{
		// Time in every frame that would already slow the server down, and for how many frames it's averaged
		constexpr float MaxFrameMs = 4.0f;
		constexpr float MaxCountedFrameMs = 40.0f;
		constexpr float AveragedFrames = 240.0f;
		// The time of a spectator, what the script already knows about the player would be lost
		constexpr std::uint64_t UnusedMs = 600000;

		if (_playerSandboxes.empty()) {
			return;
		}

		TimeStamp start = TimeStamp::Now();
		_sandboxCatchUpMs = 0.0f;
		bool isSynced = false;
		for (auto it = _playerSandboxes.begin(); it != _playerSandboxes.end(); ) {
			PlayerScriptSandbox& sandbox = *it->second;
			Actors::Player* player = nullptr;
			for (auto* otherPlayer : _levelHandler->_players) {
				if (otherPlayer->GetPlayerIndex() == it->first) {
					player = otherPlayer;
					break;
				}
			}
			// One that failed stays until the player leaves, otherwise it would be created over and over
			bool isUnused = (sandbox.IsRunning() && sandbox.GetLastMoveMs() != 0 && nowMs > sandbox.GetLastMoveMs() + UnusedMs);
			if (player == nullptr || isUnused) {
				it = _playerSandboxes.erase(it);
				continue;
			}
			if (sandbox.HasPendingWork()) {
				if (!isSynced) {
					isSynced = true;
					OnBeforeScriptCall();
				}
				sandbox.Update(player, nowMs);
			}
			++it;
		}

		// A single player who catches up after a dropout isn't a reason, it has to be slow all the time
		_sandboxFrameMs += (std::clamp(start.GetMillisecondsSince() - _sandboxCatchUpMs, 0.0f, MaxCountedFrameMs) - _sandboxFrameMs) / AveragedFrames;
		if (_sandboxFrameMs > MaxFrameMs) {
			LOGW("[AC] Level script is too slow to be repeated for all players");
			_areSandboxesDisabled = true;
			_playerSandboxes.clear();
		}
	}

	void LevelScriptLoader::AddTriggerToSandbox(std::uint64_t ownerId, std::uint8_t triggerId, bool state)
	{
		for (auto& pair : _playerSandboxes) {
			if (pair.second->GetOwnerId() == ownerId) {
				pair.second->AddTrigger(triggerId, state);
			}
		}
	}

	void LevelScriptLoader::AddPacketToSandbox(std::uint64_t ownerId, ArrayView<const std::uint8_t> data)
	{
		for (auto& pair : _playerSandboxes) {
			if (pair.second->GetOwnerId() == ownerId) {
				pair.second->AddPacket(data);
			}
		}
	}

	bool LevelScriptLoader::OnDraw(UI::HUD* hud, Actors::Player* player, const Rectf& view, DrawType type)
	{
		bool overrideDraw = false;
		// JJ2+ has one size of the view everywhere, scripts lay things out in `onMain()` and draw them here (level guides) - so
		// they draw in the pixels of the level, whatever the size of the HUD is
		float hudScale = GetHudScale();
		auto toScriptSize = [hudScale](float size, std::int32_t levelSize) {
			// The same number as outside of the hooks, without a difference by the rounding
			std::int32_t result = std::int32_t(size / hudScale + 0.5f);
			return (std::abs(result - levelSize) <= 1 ? levelSize : result);
		};
		Vector2i areaSize(toScriptSize(view.W, subVideoW), toScriptSize(view.H, subVideoH));
		for (const ScriptModule& module : _modules) {
			asIScriptFunction* func;
			switch (type) {
				case DrawType::WeaponAmmo: func = module.OnDrawAmmo; break;
				case DrawType::Health: func = module.OnDrawHealth; break;
				case DrawType::Lives: func = module.OnDrawLives; break;
				case DrawType::PlayerTimer: func = module.OnDrawPlayerTimer; break;
				case DrawType::Score: func = module.OnDrawScore; break;
				case DrawType::GameModeHUD: func = module.OnDrawGameModeHUD; break;
				default: func = nullptr; break;
			}
			if (func == nullptr) {
				continue;
			}

			// Of the area of the player only for the hook
			std::int32_t* const videoSizes[6] = { &checkedMaxSubVideoWidth, &checkedMaxSubVideoHeight, &realVideoW, &realVideoH, &subVideoW, &subVideoH };
			std::int32_t prevVideoSizes[6];
			for (std::size_t i = 0; i < arraySize(videoSizes); i++) {
				prevVideoSizes[i] = *videoSizes[i];
			}
			checkedMaxSubVideoWidth = (_maxResolution.X > 0 ? _maxResolution.X : areaSize.X);
			checkedMaxSubVideoHeight = (_maxResolution.Y > 0 ? _maxResolution.Y : areaSize.Y);
			realVideoW = areaSize.X;
			realVideoH = areaSize.Y;
			subVideoW = areaSize.X;
			subVideoH = areaSize.Y;

			// The draws of every hook of the HUD in a frame, so each is drawn over the ones before it
			std::uint32_t frame = theApplication().GetFrameCount();
			bool firstInFrame = (_canvasFrame != frame);
			if (firstInFrame || _canvasHud != hud) {
				_canvasFrame = frame;
				_canvasHud = hud;
				_canvasDrawCount = 0;
			}

			// The objects don't change between the hooks of the HUD in a frame, only by what the scripts write, which their
			// views keep - so they're pulled only before the first one
			if (firstInFrame) {
				OnBeforeScriptCall();
			} else {
				BeginPlayerStateReport();
			}
			asIScriptContext* ctx = GetEngine()->RequestContext();

			ctx->Prepare(func);

			jjPLAYER* p = GetPlayerBackingStore(player);
			ctx->SetArgObject(0, p);
			*_hookCanvas = jjCANVAS(hud, Vector2f::Zero, float(areaSize.X), &_canvasDrawCount, UI::HUD::MainLayer, UI::HUD::FontLayer - 1);
			ctx->SetArgObject(1, _hookCanvas.get());

			float prevLayerScale = hud->LayerScale;
			Vector2f prevLayerOffset = hud->LayerOffset;
			_hudOffset = Vector2f(view.X, view.Y);
			hud->LayerOffset = prevLayerOffset + _hudOffset * prevLayerScale;
			hud->LayerScale = prevLayerScale * hudScale;

			_drawingHud = true;
			_gameDrawsWeaponHud = false;
			std::int32_t r = ctx->Execute();
			_drawingHud = false;

			hud->LayerScale = prevLayerScale;
			hud->LayerOffset = prevLayerOffset;
			if (r == asEXECUTION_FINISHED) {
				// The hook of the weapons may have left the ammo to the game, the rest the script drew stays
				overrideDraw |= (ctx->GetReturnByte() != 0 && !(type == DrawType::WeaponAmmo && _gameDrawsWeaponHud));
			} else if (r == asEXECUTION_EXCEPTION) {
				LogException(ctx);
			}
			_gameDrawsWeaponHud = false;
			_hookCanvas->Target = nullptr;
			_hookCanvas->DrawCount = nullptr;

			GetEngine()->ReturnContext(ctx);
			OnAfterScriptCall();

			for (std::size_t i = 0; i < arraySize(videoSizes); i++) {
				*videoSizes[i] = prevVideoSizes[i];
			}
		}

		return overrideDraw;
	}

	void LevelScriptLoader::OnDrawLayers(UI::Canvas* canvas)
	{
		auto tileMap = _levelHandler->TileMap();
		const Viewport* viewport = RenderResources::GetCurrentViewport();
		if (tileMap == nullptr || viewport == nullptr) {
			return;
		}
		Actors::Player* player = nullptr;
		for (auto& playerViewport : _levelHandler->_assignedViewports) {
			if (playerViewport->_view.get() == viewport) {
				player = runtime_cast<Actors::Player>(playerViewport->_targetActor);
				break;
			}
		}
		if (player == nullptr) {
			return;
		}

		// As JJ2+, from the back to the front, the layers placed for the view as they're drawn (see Tiles::TileMap::OnDraw())
		Rectf view = viewport->GetCullingRect();
		asIScriptContext* ctx = nullptr;
		for (std::int32_t number = 8; number >= 1; number--) {
			bool hasHook = std::any_of(_modules.begin(), _modules.end(), [number](const ScriptModule& module) { return module.OnDrawLayer[number - 1] != nullptr; });
			std::int32_t index = GetLayerIndex(number);
			// As measured in JJ2+, a layer out of the order or without `hasTiles` doesn't call its hook
			if (!hasHook || index < 0 || index >= std::int32_t(tileMap->_layers.size()) || !tileMap->_layers[index].Visible) {
				continue;
			}

			// In front of the tiles of the layer, behind what's drawn on the layer (see GetLayerDrawZ()) - the sprite layer
			// has the objects in front
			std::uint16_t firstLayer = std::uint16_t(tileMap->_layers[index].Description.Depth + 1);
			std::uint16_t lastLayer = std::uint16_t(number == 4 ? ILevelHandler::SpritePlaneZ - 1 : std::max<std::int32_t>(GetLayerDrawZ(number) - 1, firstLayer));
			std::uint16_t drawCount = 0;
			if (ctx == nullptr) {
				OnBeforeScriptCall();
				ctx = GetEngine()->RequestContext();
			}
			for (const ScriptModule& module : _modules) {
				if (module.OnDrawLayer[number - 1] == nullptr) {
					continue;
				}
				*_hookCanvas = jjCANVAS(canvas, tileMap->GetLayerOrigin(index, view.Center(), view.GetSize()), view.W, &drawCount, firstLayer, lastLayer);
				ctx->Prepare(module.OnDrawLayer[number - 1]);
				ctx->SetArgObject(0, GetPlayerBackingStore(player));
				ctx->SetArgObject(1, _hookCanvas.get());
				_drawingLayers = true;
				if (ctx->Execute() == asEXECUTION_EXCEPTION) {
					LogException(ctx);
				}
				_drawingLayers = false;
				_hookCanvas->Target = nullptr;
				_hookCanvas->DrawCount = nullptr;
			}
			if (number == 8) {
				ApplyUseLayer8Speeds();
			}
		}
		if (ctx != nullptr) {
			GetEngine()->ReturnContext(ctx);
			OnAfterScriptCall();
		}
	}

	void LevelScriptLoader::SetUseLayer8Speeds(bool value)
	{
		_useLayer8Speeds = value;
		if (!_drawingLayers) {
			ApplyUseLayer8Speeds();
		}
	}

	void LevelScriptLoader::ApplyUseLayer8Speeds()
	{
		auto tileMap = _levelHandler->TileMap();
		std::int32_t index = GetLayerIndex(8);
		if (tileMap == nullptr || index < 0 || index >= std::int32_t(tileMap->_layers.size())) {
			return;
		}
		auto& description = tileMap->_layers[index].Description;
		if (_layer8Fixed < 0) {
			_layer8Fixed = (description.SpeedModelX == Tiles::LayerSpeedModel::AlwaysOnTop &&
				description.SpeedModelY == Tiles::LayerSpeedModel::AlwaysOnTop ? 1 : 0);
		}
		if (_layer8Fixed != 0) {
			Tiles::LayerSpeedModel model = (_useLayer8Speeds ? Tiles::LayerSpeedModel::Default : Tiles::LayerSpeedModel::AlwaysOnTop);
			description.SpeedModelX = model;
			description.SpeedModelY = model;
		}
	}

	bool LevelScriptLoader::GetPlayerTimer(Actors::Player* player, float& secondsLeft, bool& isPaused) const
	{
		auto it = _playerBackingStore.find(player->GetPlayerIndex());
		if (it == _playerBackingStore.end() || it->second->_timerState == 0) { // STOPPED
			return false;
		}
		secondsLeft = std::max(it->second->_timerLeft, 0.0f) / FrameTimer::FramesPerSecond;
		isPaused = (it->second->_timerState == 2); // PAUSED
		return true;
	}

	void LevelScriptLoader::OnPlayerDied(Actors::Player* player, Actors::ActorBase* collider)
	{
		auto it = _playerBackingStore.find(player->GetPlayerIndex());
		if (it != _playerBackingStore.end()) {
			if (!it->second->_timerPersists) {
				it->second->_timerState = 0; // STOPPED
			}
			it->second->LeaveBossFight();
		}
		// JJ2+ lets a freeze of the camera go on death, an online game doesn't go back to a checkpoint, which does it too
		_levelHandler->OverrideCameraView(player, CameraOverride::Follow, 0.0f, CameraOverride::Follow, 0.0f, false, true);

		if (!_reportsPlayerState) {
			auto* killer = runtime_cast<Actors::Player>(collider);
			CallOnRoast(GetPlayerBackingStore(player), killer != nullptr ? GetPlayerBackingStore(killer) : nullptr);
		}
		// A client is told of every death by the server, its own ones too, see OnRoast()
	}

	void LevelScriptLoader::OnRoast(std::int32_t victimID, std::int32_t killerID)
	{
		if (GetContextType() == ScriptContextType::Legacy) {
			jjPLAYER* victim = GetPlayerBackingStore(victimID);
			CallOnRoast(victim, killerID >= 0 ? GetPlayerBackingStore(killerID) : nullptr);
		}
	}

	void LevelScriptLoader::CallOnRoast(jjPLAYER* victim, jjPLAYER* killer)
	{
		if (killer == nullptr) {
			// As JJ2+ has it, whoever fell into a pit or was hurt by an enemy is the killer too
			killer = victim;
		}
		for (const ScriptModule& module : _modules) {
			asIScriptFunction* func = (module.Module != nullptr ? module.Module->GetFunctionByName("onRoast") : nullptr);
			if (func == nullptr) {
				continue;
			}

			OnBeforeScriptCall();
			asIScriptContext* ctx = GetEngine()->RequestContext();
			ctx->Prepare(func);
			for (std::uint32_t i = 0; i < 2; i++) {
				int typeId = 0;
				if (func->GetParam(i, &typeId) >= 0 && (typeId & (asTYPEID_OBJHANDLE | asTYPEID_APPOBJECT)) == (asTYPEID_OBJHANDLE | asTYPEID_APPOBJECT) &&
					GetEngine()->GetTypeInfoById(typeId)->GetName() == "jjPLAYER"_s) {
					ctx->SetArgObject(i, i == 0 ? victim : killer);
				}
			}

			std::int32_t r = ctx->Execute();
			if (r == asEXECUTION_EXCEPTION) {
				LogException(ctx);
			}

			GetEngine()->ReturnContext(ctx);
			OnAfterScriptCall();
		}
	}

	void LevelScriptLoader::RegisterBuiltInFunctions(asIScriptEngine* engine, ScriptContextType contextType)
	{
		if (contextType != ScriptContextType::Legacy) {
			// JJ2+ has none of these, so its scripts can have classes of their own with the same names (`vec2`)
			RegisterMath(engine);
#if defined(WITH_IMGUI)
			RegisterImGuiBindings(engine);
#endif
		}
		RegisterRef(engine);
		RegisterString(engine);
		RegisterArray(engine);
		RegisterDictionary(engine);

		// Math functions
		int r;
		/** @brief Cosine of an angle given in radians */
		r = engine->RegisterGlobalFunction("float cos(float)", asFUNCTIONPR(cosf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/** @brief Sine of an angle given in radians */
		r = engine->RegisterGlobalFunction("float sin(float)", asFUNCTIONPR(sinf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/** @brief Tangent of an angle given in radians */
		r = engine->RegisterGlobalFunction("float tan(float)", asFUNCTIONPR(tanf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);

		/**
		 * @brief Arc cosine in radians
		 *
		 * Returns an angle in the range 0 to pi. The argument must be in the range -1 to 1, otherwise the result is NaN.
		 */
		r = engine->RegisterGlobalFunction("float acos(float)", asFUNCTIONPR(acosf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Arc sine in radians
		 *
		 * Returns an angle in the range -pi/2 to pi/2. The argument must be in the range -1 to 1, otherwise the result is NaN.
		 */
		r = engine->RegisterGlobalFunction("float asin(float)", asFUNCTIONPR(asinf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Arc tangent in radians
		 *
		 * Returns an angle in the range -pi/2 to pi/2.
		 * @see @ref atan2()
		 */
		r = engine->RegisterGlobalFunction("float atan(float)", asFUNCTIONPR(atanf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Angle of a direction vector in radians
		 *
		 * Takes the Y component first and the X component second, as in C. Uses the signs of both to pick
		 * the quadrant, so the result covers the full range -pi to pi.
		 */
		r = engine->RegisterGlobalFunction("float atan2(float, float)", asFUNCTIONPR(atan2f, (float, float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);

		/** @brief Hyperbolic cosine */
		r = engine->RegisterGlobalFunction("float cosh(float)", asFUNCTIONPR(coshf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/** @brief Hyperbolic sine */
		r = engine->RegisterGlobalFunction("float sinh(float)", asFUNCTIONPR(sinhf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/** @brief Hyperbolic tangent */
		r = engine->RegisterGlobalFunction("float tanh(float)", asFUNCTIONPR(tanhf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);

		/**
		 * @brief Natural (base e) logarithm
		 *
		 * Zero gives negative infinity, negative values give NaN.
		 */
		r = engine->RegisterGlobalFunction("float log(float)", asFUNCTIONPR(logf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Base 10 logarithm
		 *
		 * Zero gives negative infinity, negative values give NaN.
		 */
		r = engine->RegisterGlobalFunction("float log10(float)", asFUNCTIONPR(log10f, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);

		/**
		 * @brief Raises a number to a power
		 *
		 * Takes the base first and the exponent second. A negative base with a non-integer exponent gives NaN.
		 */
		r = engine->RegisterGlobalFunction("float pow(float, float)", asFUNCTIONPR(powf, (float, float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Square root
		 *
		 * Negative values give NaN.
		 */
		r = engine->RegisterGlobalFunction("float sqrt(float)", asFUNCTIONPR(sqrtf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);

		/** @brief Rounds up to the nearest whole number */
		r = engine->RegisterGlobalFunction("float ceil(float)", asFUNCTIONPR(ceilf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/** @brief Absolute value of a floating-point number */
		r = engine->RegisterGlobalFunction("float abs(float)", asFUNCTIONPR(fabsf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/** @brief Rounds down to the nearest whole number */
		r = engine->RegisterGlobalFunction("float floor(float)", asFUNCTIONPR(floorf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Fractional part of a number
		 *
		 * Removes the whole part and keeps the sign, so `fraction(2.75)` is `0.75` and `fraction(-2.75)` is `-0.75`.
		 */
		r = engine->RegisterGlobalFunction("float fraction(float)", asFUNCTIONPR(asFractionf, (float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);

		/**
		 * @brief Returns whether two floating-point numbers are nearly equal
		 *
		 * Takes the two values and an optional tolerance. Equal values always match. If either value is
		 * zero, the absolute difference is compared to the tolerance. Otherwise the test is relative:
		 * the difference divided by the sum of both absolute values must be less than the tolerance.
		 */
		r = engine->RegisterGlobalFunction("bool closeTo(float, float, float = 0.00001f)", asFUNCTION(asCloseTo), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Returns whether two double-precision numbers are nearly equal
		 *
		 * Same test as the `float` overload, with a smaller default tolerance.
		 */
		r = engine->RegisterGlobalFunction("bool closeTo(double, double, double = 0.0000000001)", asFUNCTION(asCloseToDouble), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Reinterprets 32 bits as a `float`
		 *
		 * The bits are taken as an IEEE 754 single-precision number without any numeric conversion.
		 * @see @ref fpToIEEE()
		 */
		r = engine->RegisterGlobalFunction("float fpFromIEEE(uint)", asFUNCTION(asFloatFromIEEE), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Raw IEEE 754 bits of a `float`
		 *
		 * Returns the bit pattern of the number unchanged, not its numeric value.
		 * @see @ref fpFromIEEE()
		 */
		r = engine->RegisterGlobalFunction("uint fpToIEEE(float)", asFUNCTION(asFloatToIEEE), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Reinterprets 64 bits as a `double`
		 *
		 * The bits are taken as an IEEE 754 double-precision number without any numeric conversion.
		 * @see @ref fpToIEEE()
		 */
		r = engine->RegisterGlobalFunction("double fpFromIEEE(uint64)", asFUNCTION(asDoubleFromIEEE), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Raw IEEE 754 bits of a `double`
		 *
		 * Returns the bit pattern of the number unchanged, not its numeric value.
		 * @see @ref fpFromIEEE()
		 */
		r = engine->RegisterGlobalFunction("uint64 fpToIEEE(double)", asFUNCTION(asDoubleToIEEE), asCALL_CDECL); RETURN_ASSERT(r >= 0);

		// Needs the array type, so it can't be part of RegisterString()
		RegisterStringUtils(engine);
	}

	void LevelScriptLoader::RegisterLegacyFunctions(asIScriptEngine* engine)
	{
		// JJ2+ Declarations (provided by JJ2+ team on 2023/01/06), registered by the parts of the API in Legacy/ - in this
		// order, a type has to be registered before what uses it
		RegisterLegacyGame(engine);
		RegisterLegacyPlayer(engine);
		RegisterLegacyScreen(engine);
		RegisterLegacyLayerGlobals(engine);
		RegisterLegacyPalette(engine);
		RegisterLegacyCanvas(engine);
		RegisterLegacyTexturedBackground(engine);
		RegisterLegacyLevel(engine);
		RegisterLegacySound(engine);
		RegisterLegacyCharacters(engine);
		RegisterLegacyObjects(engine);
		RegisterLegacyParticles(engine);
		RegisterLegacyStream(engine);
		RegisterLegacyAnimations(engine);
		RegisterLegacyPixelMaps(engine);
		RegisterLegacyLayers(engine);
		RegisterLegacyPlayerDraw(engine);
		RegisterLegacyEnumValues(engine);
		RegisterLegacyMlle(engine);
	}

	void LevelScriptLoader::RegisterStandardFunctions(asIScriptEngine* engine, asIScriptModule* module)
	{
		int r;
		r = engine->RegisterGlobalFunction("int Random()", asFUNCTIONPR(asRandom, (), std::int32_t), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("int Random(int)", asFUNCTIONPR(asRandom, (std::int32_t), std::int32_t), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("float Random(float, float)", asFUNCTIONPR(asRandom, (float, float), float), asCALL_CDECL); RETURN_ASSERT(r >= 0);

		r = engine->RegisterGlobalFunction("void Print(const string &in)", asFUNCTION(asScript), asCALL_CDECL); RETURN_ASSERT(r >= 0);

		r = engine->RegisterGlobalFunction("uint8 get_Difficulty()", asFUNCTION(asGetDifficulty), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("bool get_IsReforged()", asFUNCTION(asIsReforged), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("int get_LevelWidth()", asFUNCTION(asGetLevelWidth), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("int get_LevelHeight()", asFUNCTION(asGetLevelHeight), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("float get_ElapsedFrames()", asFUNCTION(asGetElapsedFrames), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("float get_AmbientLight()", asFUNCTION(asGetAmbientLight), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("void set_AmbientLight(float)", asFUNCTION(asSetAmbientLight), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("float get_WaterLevel()", asFUNCTION(asGetWaterLevel), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("void set_WaterLevel(float)", asFUNCTION(asSetWaterLevel), asCALL_CDECL); RETURN_ASSERT(r >= 0);

		r = engine->RegisterGlobalFunction("void PreloadMetadata(const string &in)", asFUNCTION(asPreloadMetadata), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("void RegisterSpawnable(int, const string &in)", asFUNCTION(asRegisterSpawnable), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("void Spawn(int, int, int)", asFUNCTION(asSpawnEvent), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("void Spawn(int, int, int, const array<uint8> &in)", asFUNCTION(asSpawnEventParams), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("void Spawn(const string &in, int, int)", asFUNCTION(asSpawnType), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("void Spawn(const string &in, int, int, const array<uint8> &in)", asFUNCTION(asSpawnTypeParams), asCALL_CDECL); RETURN_ASSERT(r >= 0);

		r = engine->RegisterGlobalFunction("void ChangeLevel(int, const string &in = string())", asFUNCTION(asChangeLevel), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		//r = engine->RegisterGlobalFunction("void MusicPlay(const string &in)", asFUNCTION(asMusicPlay), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("void ShowLevelText(const string &in)", asFUNCTION(asShowLevelText), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		r = engine->RegisterGlobalFunction("void SetWeather(uint8, uint8)", asFUNCTION(asSetWeather), asCALL_CDECL); RETURN_ASSERT(r >= 0);

		// Game-specific classes, the base classes of actors are declared in script code (see OnAddGameSections())
		ScriptActorWrapper::RegisterFactory(engine);
		ScriptPlayerWrapper::RegisterFactory(engine);
	}

	void LevelScriptLoader::OverridePlayerInput(Actors::Player* player, PlayerAction action, bool value)
	{
		if (player == nullptr) {
			return;
		}

		// `_playerInputs` is only as wide as the local control schemes, but a multiplayer player index comes
		// from MpLevelHandler::FindFreePlayerId() and is not bounded by that at all - writing at such an index
		// would run off the end of the array. Remote players have no local input state to override anyway.
		std::int32_t playerIndex = player->GetPlayerIndex();
		if (playerIndex < 0 || playerIndex >= ControlScheme::MaxSupportedPlayers) {
			return;
		}

		// Kept until the next tick, the frames without one are applied it again (see ApplyInputOverrides())
		std::uint64_t bit = (1ull << (std::int32_t)action);
		_inputOverrideMask[playerIndex] |= bit;
		if (value) {
			_inputOverrideValue[playerIndex] |= bit;
		} else {
			_inputOverrideValue[playerIndex] &= ~bit;
		}
		ApplyInputOverrides(playerIndex);
	}

	void LevelScriptLoader::ApplyInputOverrides(std::int32_t playerIndex)
	{
		std::uint64_t mask = _inputOverrideMask[playerIndex];
		if (mask == 0) {
			return;
		}

		// Written straight into the state the input was collected into, rather than kept as a separate
		// override: the collection happens once at the start of the frame and everything downstream
		// (PlayerActionPressed(), PlayerActionHit(), PlayerHorizontalMovement()) reads it from here, so a
		// script tick that runs afterwards is simply the last word on what was pressed. It also means the
		// press/release edges keep working, because next frame's PressedActionsLast comes from this.
		auto& input = _levelHandler->_playerInputs[playerIndex];
		input.PressedActions = (input.PressedActions & ~mask) | (_inputOverrideValue[playerIndex] & mask);

		// The directions are also read as an axis, which is what the movement code actually uses, so the two
		// representations have to be kept in step. Both directions are re-read from the bitmask: a script that
		// releases one direction while the other is still held ("p.keyRight = true; p.keyLeft = false;") would
		// otherwise zero the whole axis and stop the player dead, and the outcome would depend on the order the
		// two properties were assigned.
		auto isPressed = [&input](PlayerAction action) {
			return ((input.PressedActions & (1ull << (std::int32_t)action)) != 0);
		};
		auto isOverridden = [mask](PlayerAction action) {
			return ((mask & (1ull << (std::int32_t)action)) != 0);
		};
		if (isOverridden(PlayerAction::Left) || isOverridden(PlayerAction::Right)) {
			input.RequiredMovement.X = (isPressed(PlayerAction::Right) ? 1.0f : (isPressed(PlayerAction::Left) ? -1.0f : 0.0f));
		}
		if (isOverridden(PlayerAction::Up) || isOverridden(PlayerAction::Down)) {
			input.RequiredMovement.Y = (isPressed(PlayerAction::Down) ? 1.0f : (isPressed(PlayerAction::Up) ? -1.0f : 0.0f));
		}
	}

	jjPLAYER* LevelScriptLoader::GetPlayerBackingStore(Actors::Player* player)
	{
		auto it = _playerBackingStore.find(player->GetPlayerIndex());
		if (it != _playerBackingStore.end()) {
			// Not to an actor that left, which its bullets keep alive for a while (see OnPlayerRemoved())
			if (it->second->_player != player && !player->GetState(Actors::ActorState::IsDestroyed)) {
				it->second->Rebind(player);
			}
			it->second->SyncPropertiesToBackingStore();
			return it->second.get();
		}

		Actors::Player* bound = (player->GetState(Actors::ActorState::IsDestroyed) ? nullptr : player);
		auto [result, success] = _playerBackingStore.emplace(player->GetPlayerIndex(), std::make_unique<jjPLAYER>(this, bound));
		DEATH_DEBUG_ASSERT(success);
		result->second->SyncPropertiesToBackingStore();
		return result->second.get();
	}

	void LevelScriptLoader::DrawPlayersInSpriteMode()
	{
		// A sprite mode a player can't draw itself in, once for the ticks of this frame (the canvas was cleared)
		for (auto& store : _playerBackingStore) {
			store.second->DrawInSpriteMode();
		}
		for (auto& store : _remotePlayerBackingStore) {
			store.second->DrawInSpriteMode();
		}
	}

	jjPLAYER* LevelScriptLoader::FindPlayerBackingStore(Actors::Player* player) const
	{
		auto it = _playerBackingStore.find(player->GetPlayerIndex());
		return (it != _playerBackingStore.end() && it->second->_player == player ? it->second.get() : nullptr);
	}

	void LevelScriptLoader::OnPlayerRemoved(Actors::Player* player, bool isLeaving)
	{
		// Scripts may keep the handle, it stays as an absent player
		auto it = _playerBackingStore.find(player->GetPlayerIndex());
		if (it != _playerBackingStore.end() && it->second->_player == player) {
			if (isLeaving) {
				it->second->ResetLook();
			}
			it->second->Rebind(nullptr);
		}
		// What the last tick drew where the player was is drawn until the next one
		if (_worldCanvas != nullptr) {
			_worldCanvas->ReleaseAnchor(player);
		}
	}

	jjPLAYER* LevelScriptLoader::GetPlayerBackingStore(std::int32_t playerID)
	{
		if (Actors::Player* player = GetPlayerByScriptID(playerID)) {
			return GetPlayerBackingStore(player);
		}

		// On a client, a player of another machine as scripts read it (the bullets of its sword follow it)
		if (playerID >= 0 && playerID < UINT8_MAX && GetRemotePlayerActor(playerID) != nullptr) {
			auto it = _remotePlayerBackingStore.find(std::uint8_t(playerID));
			if (it == _remotePlayerBackingStore.end()) {
				it = _remotePlayerBackingStore.emplace(std::uint8_t(playerID), std::make_unique<jjPLAYER>(this, nullptr)).first;
				it->second->SetRemotePlayer(playerID);
			} else {
				it->second->RefreshRemotePlayer();
			}
			return it->second.get();
		}

		// Scripts go through all the players in `jjPlayers` and check `isActive`, so a missing one can't be null - each number
		// keeps what a script gives it (furs of rabbits it draws)
		if (playerID >= 0 && playerID < std::int32_t(arraySize(_absentPlayers))) {
			if (_absentPlayers[playerID] == nullptr) {
				_absentPlayers[playerID] = std::make_unique<jjPLAYER>(this, nullptr);
			}
			return _absentPlayers[playerID].get();
		}
		if (_absentPlayer == nullptr) {
			_absentPlayer = std::make_unique<jjPLAYER>(this, nullptr);
		}
		return _absentPlayer.get();
	}

	jjPLAYER* LevelScriptLoader::GetLocalPlayerBackingStore(std::int32_t localIndex)
	{
		if (_standInPlayer != nullptr && localIndex == 0) {
			return GetPlayerBackingStore(_standInPlayer);
		}
		for (Actors::Player* player : _levelHandler->_players) {
			if (IsLocalPlayer(player) && localIndex-- == 0) {
				return GetPlayerBackingStore(player);
			}
		}
		if (_reportsPlayerState && localIndex == 0) {
			// The player of a client comes later than the script, which may keep the handle until then
			auto it = _playerBackingStore.find(0);
			if (it == _playerBackingStore.end()) {
				it = _playerBackingStore.emplace(std::uint8_t(0), std::make_unique<jjPLAYER>(this, nullptr)).first;
				it->second->_absentFur = PreferencesCache::PlayerFurColors[0];
				it->second->SyncAbsentLocalPlayer();
			}
			it->second->isLocal = true;
			return it->second.get();
		}
		return GetPlayerBackingStore(-1);
	}

	std::int32_t LevelScriptLoader::GetLocalPlayerCount() const
	{
		std::int32_t count = 0;
		for (Actors::Player* player : _levelHandler->_players) {
			if (IsLocalPlayer(player)) {
				count++;
			}
		}
		// Never 0 as in JJ2+, scripts size arrays by it (a client's player comes later, a dedicated server has none)
		if (count == 0) {
			count = 1;
		}
		return count;
	}

	Actors::Player* LevelScriptLoader::GetPlayerByScriptID(std::int32_t playerID) const
	{
		if (playerID < 0) {
			return nullptr;
		}
		for (Actors::Player* player : _levelHandler->_players) {
			if (GetScriptPlayerID(player) == playerID) {
				return player;
			}
		}
		return nullptr;
	}

	std::shared_ptr<Actors::ActorBase> LevelScriptLoader::CreateActorInstance(asITypeInfo* typeInfo)
	{
		// Only the first field of a class derived from ActorBase is the C++ side of the actor
		asIScriptModule* module = (typeInfo != nullptr ? typeInfo->GetModule() : nullptr);
		asITypeInfo* baseType = (module != nullptr ? module : GetMainModule())->GetTypeInfoByName("ActorBase");
		if (typeInfo == nullptr || baseType == nullptr || !typeInfo->DerivesFrom(baseType)) {
			return nullptr;
		}

		asIScriptObject* obj = static_cast<asIScriptObject*>(GetEngine()->CreateScriptObject(typeInfo));
		if (obj == nullptr) {
			// The constructor failed
			return nullptr;
		}

		ScriptActorWrapper* actor = *static_cast<ScriptActorWrapper**>(obj->GetAddressOfProperty(0));
		if (actor == nullptr) {
			obj->Release();
			return nullptr;
		}

		// The reference of the C++ side keeps the script side alive, which may be held by the script even longer
		actor->AddRef();
		obj->Release();
		return std::shared_ptr<Actors::ActorBase>(actor, [](ScriptActorWrapper* ptr) {
			ptr->Release();
		});
	}

	ArrayView<Actors::Player* const> LevelScriptLoader::GetPlayers() const
	{
		return _levelHandler->_players;
	}

	uint8_t LevelScriptLoader::asGetDifficulty()
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return (uint8_t)_this->_levelHandler->_difficulty;
	}

	bool LevelScriptLoader::asIsReforged()
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return (uint8_t)_this->_levelHandler->_isReforged;
	}

	std::int32_t LevelScriptLoader::asGetLevelWidth()
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return _this->_levelHandler->_tileMap->GetLevelBounds().X;
	}

	std::int32_t LevelScriptLoader::asGetLevelHeight()
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return _this->_levelHandler->_tileMap->GetLevelBounds().Y;
	}

	float LevelScriptLoader::asGetElapsedFrames()
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return _this->_levelHandler->_elapsedFrames;
	}

	float LevelScriptLoader::asGetAmbientLight()
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		// TODO: Viewports
		return _this->_levelHandler->_defaultAmbientLight.W;
	}

	void LevelScriptLoader::asSetAmbientLight(float value)
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		// TODO: Viewports
		_this->_levelHandler->_defaultAmbientLight.W = value;
	}

	float LevelScriptLoader::asGetWaterLevel()
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return _this->_levelHandler->_waterLevel;
	}

	void LevelScriptLoader::asSetWaterLevel(float value)
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		_this->_levelHandler->_waterLevel = value;
		_this->_levelHandler->_waterLevelTarget = value;
	}

	void LevelScriptLoader::asPreloadMetadata(const String& path)
	{
		if (Formats::LevelFile::IsSafeTileSetPath(path)) {
			ContentResolver::Get().PreloadMetadataAsync(path);
		}
	}

	asITypeInfo* LevelScriptLoader::FindTypeOfModule(const String& typeName) const
	{
		asIScriptModule* module = _modules[GetCurrentModuleIndex()].Module;
		return (module != nullptr ? module->GetTypeInfoByName(typeName.data()) : nullptr);
	}

	void LevelScriptLoader::asRegisterSpawnable(std::int32_t eventType, const String& typeName)
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();

		asITypeInfo* typeInfo = _this->FindTypeOfModule(typeName);
		if (typeInfo == nullptr) {
			return;
		}

		bool added = _this->_eventTypeToTypeInfo.emplace(eventType, typeInfo).second;
		if (added) {
			_this->_levelHandler->EventSpawner()->RegisterSpawnable((EventType)eventType, asRegisterSpawnableCallback);
		}
	}

	std::shared_ptr<Actors::ActorBase> LevelScriptLoader::asRegisterSpawnableCallback(const Actors::ActorActivationDetails& details)
	{
		if (auto* levelHandler = runtime_cast<LevelHandler>(details.LevelHandler)) {
			auto _this = levelHandler->_scripts.get();
			// Spawn() function with custom event cannot be used in OnLevelLoad(), because _scripts is not assigned yet
			if (_this != nullptr) {
				auto it = _this->_eventTypeToTypeInfo.find((int)details.Type);
				if (it != _this->_eventTypeToTypeInfo.end()) {
					auto actor = _this->CreateActorInstance(it->second);
					if (actor != nullptr) {
						actor->OnActivated(details);
					}
					return actor;
				}
			}
		}
		return nullptr;
	}

	void LevelScriptLoader::asSpawnEvent(std::int32_t eventType, std::int32_t x, std::int32_t y)
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();

		uint8_t spawnParams[Events::EventSpawner::SpawnParamsSize] { };
		auto actor = _this->_levelHandler->EventSpawner()->SpawnEvent((EventType)eventType, spawnParams, Actors::ActorState::None, Vector3i(x, y, ILevelHandler::MainPlaneZ));
		if (actor != nullptr) {
			_this->_levelHandler->AddActor(actor);
		}
	}

	void LevelScriptLoader::asSpawnEventParams(std::int32_t eventType, std::int32_t x, std::int32_t y, const CScriptArray& eventParams)
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();

		uint8_t spawnParams[Events::EventSpawner::SpawnParamsSize] { };
		std::size_t size = std::min<std::size_t>(eventParams.GetSize(), sizeof(spawnParams));
		std::memcpy(spawnParams, eventParams.At(0), size);

		auto actor = _this->_levelHandler->EventSpawner()->SpawnEvent((EventType)eventType, spawnParams, Actors::ActorState::None, Vector3i(x, y, ILevelHandler::MainPlaneZ));
		if (actor != nullptr) {
			_this->_levelHandler->AddActor(actor);
		}
	}

	void LevelScriptLoader::asSpawnType(const String& typeName, std::int32_t x, std::int32_t y)
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();

		auto actor = _this->CreateActorInstance(_this->FindTypeOfModule(typeName));
		if (actor == nullptr) {
			return;
		}

		uint8_t spawnParams[Events::EventSpawner::SpawnParamsSize] { };
		actor->OnActivated(Actors::ActorActivationDetails(
			_this->_levelHandler,
			Vector3i(x, y, ILevelHandler::MainPlaneZ),
			spawnParams
		));
		_this->_levelHandler->AddActor(actor);
	}

	void LevelScriptLoader::asSpawnTypeParams(const String& typeName, std::int32_t x, std::int32_t y, const CScriptArray& eventParams)
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();

		auto actor = _this->CreateActorInstance(_this->FindTypeOfModule(typeName));
		if (actor == nullptr) {
			return;
		}

		uint8_t spawnParams[Events::EventSpawner::SpawnParamsSize] { };
		std::size_t size = std::min<std::size_t>(eventParams.GetSize(), sizeof(spawnParams));
		std::memcpy(spawnParams, eventParams.At(0), size);

		actor->OnActivated(Actors::ActorActivationDetails(
			_this->_levelHandler,
			Vector3i(x, y, ILevelHandler::MainPlaneZ),
			spawnParams
		));
		_this->_levelHandler->AddActor(actor);
	}

	void LevelScriptLoader::asChangeLevel(std::int32_t exitType, const String& path)
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		_this->_levelHandler->HandleScriptLevelChange((ExitType)exitType, path);
	}

	void LevelScriptLoader::asShowLevelText(const String& text)
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		_this->_levelHandler->ShowLevelText(text);
	}

	void LevelScriptLoader::asSetWeather(std::uint8_t weatherType, std::uint8_t intensity)
	{
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		_this->_levelHandler->SetWeather((WeatherType)weatherType, intensity);
	}
}

#endif
