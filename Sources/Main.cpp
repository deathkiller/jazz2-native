#include "Main.h"

#if defined(DEATH_TARGET_ANDROID)
#	include "nCine/Backends/Android/AndroidApplication.h"
#	include "nCine/Backends/Android/AndroidJniHelper.h"
#elif defined(WITH_LIBRETRO)
#	include "nCine/Backends/Libretro/LibretroApplication.h"
#elif defined(DEATH_TARGET_WINDOWS_RT)
#	include "nCine/Backends/Uwp/UwpApplication.h"
#else
#	include "nCine/MainApplication.h"
#	if defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX)
#		include <unistd.h>
#	endif
#endif

#if defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX)
#	include <cerrno>
#	include <cstring>
#	include <unistd.h>
#endif

#if defined(DEATH_TARGET_PSP)
#	include "nCine/Backends/Psp/PspNetwork.h"
#endif
#include "nCine/IAppEventHandler.h"
#include "nCine/ServiceLocator.h"
#include "nCine/tracy.h"
#include "nCine/Audio/IAudioDevice.h"
#include "nCine/Base/Random.h"
#include "nCine/Graphics/BinaryShaderCache.h"
#include "nCine/Graphics/RenderResources.h"
#include "nCine/Input/IInputEventHandler.h"

#include <Core/I18n.h>
#include <Threading/Thread.h>

#include "Jazz2/IRootController.h"
#include "Jazz2/ContentResolver.h"
#include "Jazz2/PlatformWebRequest.h"
#include "Jazz2/LevelHandler.h"
#include "Jazz2/PreferencesCache.h"
#include "Jazz2/Formats/LevelFile.h"
#if defined(WITH_ANGELSCRIPT)
#	include "Jazz2/Scripting/LevelScriptLoader.h"
#	include "Jazz2/Scripting/ScriptDebugger.h"
#endif
#include "Jazz2/UI/Cinematics.h"
#include "Jazz2/UI/DiscordRpcClient.h"
#include "Jazz2/UI/InGameConsole.h"
#include "Jazz2/UI/LoadingHandler.h"
#include "Jazz2/UI/Menu/MainMenu.h"
#include "Jazz2/UI/Menu/HighscoresSection.h"
#include "Jazz2/UI/Menu/SimpleMessageSection.h"

#include "Jazz2/Compatibility/AnimSetMapping.h"
#include "Jazz2/Compatibility/AssetConverter.h"
#include "Jazz2/Compatibility/JJ2Anims.h"
#include "Jazz2/Compatibility/JJ2Data.h"
#include "Jazz2/Compatibility/JJ2Episode.h"
#include "Jazz2/Compatibility/JJ2Level.h"
#include "Jazz2/Compatibility/JJ2Strings.h"
#include "Jazz2/Compatibility/JJ2Tileset.h"
#include "Jazz2/Compatibility/EventConverter.h"

#if defined(WITH_ADMIN_PANEL)
#	include "Jazz2/UI/Administration/AdminPanel.h"
#endif

#if defined(WITH_EDITOR)
#	include "Jazz2/Editor/EditorSession.h"
#	if defined(WITH_EDITOR_TESTS) && defined(DEATH_DEBUG)
#		include "Jazz2/Tests/Editor/EditorSelfTest.h"
#	endif
#endif

#if defined(WITH_LEVEL_PACKS)
#	include "Jazz2/LevelPacks/LevelPackLibrary.h"
#endif

#if defined(WITH_MULTIPLAYER)
#	include "Jazz2/Multiplayer/KnownServers.h"
#	include "Jazz2/Multiplayer/NetworkManager.h"
#	include "Jazz2/Multiplayer/INetworkHandler.h"
#	include "Jazz2/Multiplayer/MpLevelHandler.h"
#	include "Jazz2/Multiplayer/MutatorCatalog.h"
#	include "Jazz2/Multiplayer/PacketTypes.h"
using namespace Jazz2::Multiplayer;
#endif

#if defined(DEATH_TRACE) && (defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX))
#	include "TermLogo.h"
#endif

#include <atomic>
#include <cstdlib>

#include <Containers/DateTime.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Environment.h>
#include <IO/FileSystem.h>
#include <IO/PakFile.h>
#include <IO/Compression/DeflateStream.h>
#include <IO/WebRequest.h>
#include <Utf8.h>

#if defined(WITH_THREADS)
#	include <mutex>
#endif

#if !defined(DEATH_TARGET_EMSCRIPTEN) && (defined(DEATH_TARGET_WINDOWS) || defined(WITH_CURL))
// The update check needs a WebRequest HTTP backend (WinHTTP or curl)
#	define WITH_UPDATE_CHECK
#endif

/** @brief @ref Death::Containers::StringView from @ref NCINE_VERSION */
#define NCINE_VERSION_s DEATH_PASTE(NCINE_VERSION, _s)
/** @brief @ref Death::Containers::StringView from @ref NCINE_PROTOCOL_VERSION */
#define NCINE_PROTOCOL_VERSION_s DEATH_PASTE(NCINE_PROTOCOL_VERSION, _s)
/** @brief @ref Death::Containers::StringView from @ref NCINE_PROTOCOL_VERSION_MIN */
#define NCINE_PROTOCOL_VERSION_MIN_s DEATH_PASTE(NCINE_PROTOCOL_VERSION_MIN, _s)
/** @brief @ref Death::Containers::StringView from @ref NCINE_PROTOCOL_VERSION_MAX */
#define NCINE_PROTOCOL_VERSION_MAX_s DEATH_PASTE(NCINE_PROTOCOL_VERSION_MAX, _s)

using namespace Death::IO::Compression;
using namespace Death::Threading;
using namespace nCine;
using namespace Jazz2;
using namespace Jazz2::UI;

#if defined(DEATH_TARGET_DOS)
// Marks the executable as the MS-DOS build of the game, whatever it's called, for AssetPacker to find it in a ZIP archive
// it's given to put the converted content into (see DosArchive of the tool, which knows the text up to the version)
extern "C" __attribute__((used)) const char Jazz2DosBuildMarker[] = "Jazz2 Resurrection for MS-DOS, version " NCINE_VERSION;
#endif

namespace
{
	// Whether a state change releases the outgoing handler's assets before loading the incoming ones, instead
	// of keeping both sets resident until the load finishes (see GameEventHandler::ChangeLevel). Trades some
	// reloading of shared assets for a much lower peak, which the consoles with little main memory need.
	//
	// The PlayStation 2 has 32 MB of main memory and does not need it for that - but its 4 MB of graphics
	// memory is the tightest budget of the set, and an outgoing handler's textures hold pages of it until
	// they are released. The intro cinematic's full-screen PSMCT32 frame alone is 140 of the 422 pages the
	// texture cache has.
#if defined(DEATH_TARGET_N64) || defined(DEATH_TARGET_PSP) || defined(DEATH_TARGET_DREAMCAST) || \
		defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_WIIU) || defined(DEATH_TARGET_GAMECUBE) || defined(DEATH_TARGET_3DS) || defined(DEATH_TARGET_PS2) || \
		defined(DEATH_TARGET_XBOX)
	constexpr bool ReleaseAssetsBeforeLoading = true;
#else
	constexpr bool ReleaseAssetsBeforeLoading = false;
#endif
}

class GameEventHandler : public IAppEventHandler, public IInputEventHandler, public IRootController
#if defined(WITH_MULTIPLAYER)
	, public INetworkHandler
#endif
{
public:
	static constexpr std::uint16_t StateVersion = 7;
	static constexpr StringView StateFileName = "Jazz2.resume"_s;

#if defined(WITH_MULTIPLAYER)
	static constexpr std::uint32_t MultiplayerProtocolVersion = NetworkManager::TransportProtocolVersion;
#endif

	void OnPreInitialize(AppConfiguration& config) override;
	void OnInitialize() override;
	void OnBeginFrame() override;
	void OnPostUpdate() override;
	void OnResizeWindow(std::int32_t width, std::int32_t height) override;
	void OnShutdown() override;
	void OnSuspend() override;
	void OnResume() override;
	void OnBackInvoked() override;

	void OnKeyPressed(const KeyboardEvent& event) override;
	void OnKeyReleased(const KeyboardEvent& event) override;
	void OnTextInput(const TextInputEvent& event) override;
	void OnTouchEvent(const TouchEvent& event) override;
	void OnMouseDown(const MouseEvent& event) override;
	void OnMouseUp(const MouseEvent& event) override;
	void OnMouseMove(const MouseState& state) override;
	void OnMouseWheel(const ScrollEvent& event) override;
	bool OnQuitRequest() override;

	void InvokeAsync(Function<void()>&& callback) override;
	void InvokeAsync(std::weak_ptr<void> reference, Function<void()>&& callback) override;
	void GoToMainMenu(bool afterIntro) override;
	void ChangeLevel(LevelInitialization&& levelInit) override;
	bool HasResumableState() const override;
	bool SaveStateToStream(Stream& dest);
	void ResumeStateFromStream(std::shared_ptr<Stream> src);
#if defined(WITH_LIBRETRO)
	bool OnSaveState(Stream& dest) override;
	bool OnLoadState(std::shared_ptr<Stream> src) override;
#endif
	void ResumeSavedState() override;
	bool SaveCurrentStateIfAny() override;
	void ApplyCursorPolicy() override;

#if defined(WITH_MULTIPLAYER)
	void ConnectToServer(StringView endpoint, std::uint16_t defaultPort, StringView password = {}, const Uuid* expectedServerId = nullptr) override;
	bool CreateServer(ServerInitialization&& serverInit) override;
#endif
#if defined(WITH_ADMIN_PANEL)
	void OpenAdministration() override;
	void ShowPlayerAdministration(std::uint32_t playerActorId, Vector2f pos) override;
	std::uint32_t GetAdministeredPlayer() const override {
		return (_adminPanel != nullptr ? _adminPanel->GetMarkedPlayer() : 0);
	}
	bool IsPointerOverAdministration() const override {
		return (_adminPanel != nullptr && _adminPanel->TakesPointer());
	}
	bool IsAdministrationOpen() const override {
		return (_adminPanel != nullptr);
	}
	bool IsInputTakenByAdministration(bool byGamepad) const override {
		return (_adminPanel != nullptr && _adminPanel->TakesInput(byGamepad));
	}
#endif
#if defined(WITH_EDITOR)
	void OpenEditor(Editor::EditorInitialization&& editorInit) override;
#endif
#if defined(WITH_MULTIPLAYER)

	ConnectionResult OnPeerConnected(const Peer& peer, std::uint32_t clientData) override;
	void OnPeerDisconnected(const Peer& peer, Reason reason) override;
	void OnPacketReceived(const Peer& peer, std::uint8_t channelId, std::uint8_t packetType, ArrayView<const std::uint8_t> data) override;
	// Leaves a server that sent something it shouldn't, called on the network thread
	void RejectServer(const Peer& peer, StringView packetName);
#endif

	Flags GetFlags() const override {
		return _flags;
	}

	StringView GetNewestVersion() const override {
		return _newestVersion;
	}

	float GetInitializationProgress() const override {
		if ((_flags & Flags::IsVerified) == Flags::IsVerified) {
			// Nothing is being converted anymore, so the last reported value must not be shown
			return -1.0f;
		}

		std::int32_t permille = _initializationProgress.load(std::memory_order_relaxed);
		return (permille < 0 ? -1.0f : permille * 0.001f);
	}

	SceneViewInfo GetLastSceneView() const override {
		return _lastSceneView;
	}

#if defined(NCINE_HAS_WRITABLE_CACHE)
	void RefreshCacheLevels(bool recreateAll, Compatibility::ConversionProgress progress) override;
#else
	void RefreshCacheLevels(bool recreateAll, Compatibility::ConversionProgress progress) override {}
#endif

private:
#if defined(WITH_MULTIPLAYER)
#endif

	Flags _flags = Flags::None;
	// Written by the conversion (on the parallel initialization thread) and read by the loading screen, in
	// per mille to avoid relying on a lock-free `std::atomic<float>`; -1 until something is reported
	std::atomic<std::int32_t> _initializationProgress{-1};
	std::int32_t _backInvokedTimeLeft = 0;
	std::shared_ptr<IStateHandler> _currentHandler;
	// How the previous state handler showed the world, see RememberSceneView()
	SceneViewInfo _lastSceneView = {};
	SmallVector<Pair<std::weak_ptr<void>, Function<void()>>> _pendingCallbacks;
#if defined(WITH_THREADS)
	std::mutex _pendingCallbacksLock;
#endif
	String _newestVersion;
#if defined(WITH_MULTIPLAYER)
	std::unique_ptr<NetworkManager> _networkManager;
#	if defined(WITH_ADMIN_PANEL)
	// Not a part of a level, so it stays open when the level changes
	std::unique_ptr<UI::Administration::AdminPanel> _adminPanel;
	bool _wasCursorNeeded = false;
#	endif
	std::unique_ptr<Stream> _streamedAsset;
	// What the server offered the last time, nothing else is downloaded from it; only the network thread of the client uses these
	SmallVector<Pair<std::uint8_t, String>> _offeredAssets;
	String _streamedAssetPath;
	std::int64_t _streamedAssetRemaining = 0;
	std::int64_t _downloadedSize = 0;
	// `_currentHandler` is owned by the main thread, so no other thread may read it directly. The network thread
	// goes through `AcquireNetworkLevelHandler()`, which hands out a strong reference taken under the lock - that
	// both keeps the handler alive for the whole call and can't observe a half-written pointer. Anything that
	// mutates the level (the stdin console commands) is marshaled to the main thread with `InvokeAsync()` instead
	std::shared_ptr<MpLevelHandler> _networkLevelHandler;
#	if defined(WITH_THREADS)
	std::mutex _networkLevelHandlerLock;
#	endif
	// Set by the network thread once the client has found the server incompatible (see `ServerPacketType::HelloResponse`),
	// the rest of what the server sends is then ignored until the connection is torn down; reset for each new connection
	std::atomic<bool> _serverRejected{false};

	// Collects what a server is told about the player when connecting
	AuthRequest CreateAuthRequest() const;
	// Raised for each new connection, what the previous one left behind for the main thread must not end this one
	std::atomic<std::uint32_t> _connectionId{0};
#endif

#if defined(WITH_THREADS) && !defined(DEATH_TARGET_EMSCRIPTEN)
	// Whether the thread started in OnInitialize() is still running, see OnShutdown()
	std::atomic<bool> _isInitializationRunning{false};
#endif

	void OnBeginInitialize();
	void OnAfterInitialize();
	void SetStateHandler(std::shared_ptr<IStateHandler>&& handler);
	void ReleasePreviousHandler();
	void RememberSceneView();
#if defined(WITH_MULTIPLAYER)
	void RefreshNetworkLevelHandler();
	std::shared_ptr<MpLevelHandler> AcquireNetworkLevelHandler();
#endif
	void WaitForVerify();
#if defined(NCINE_HAS_WRITABLE_CACHE)
	void RefreshCache();
#endif
#if defined(WITH_UPDATE_CHECK)
	void CheckUpdates();
#endif
	bool SetLevelHandler(const LevelInitialization& levelInit);
#if defined(WITH_MULTIPLAYER)
	bool ReturnToPreviousLevel(LevelInitialization& levelInit, StringView previousLevelName);
	bool QuitIfDedicatedServer(StringView levelName);
#endif
	void HandleEndOfGame(const LevelInitialization& levelInit, bool playerDied);
#if defined(WITH_ADMIN_PANEL)
	// Returns `false` if the player isn't an admin of the server
	bool CreateAdminPanel();
	// The pointer is seen over the administration, and wherever keys go to it
	bool IsCursorNeededByAdministration() const {
		return (IsInputTakenByAdministration(false) || IsPointerOverAdministration());
	}
#endif
	void RemoveResumableStateIfAny();
#if defined(DEATH_TARGET_ANDROID)
	void ApplyActivityIcon();
#endif
#if defined(WITH_MULTIPLAYER) && defined(WITH_THREADS) && !defined(DEATH_TARGET_EMSCRIPTEN)
	void RunDedicatedServer(StringView configPath);
	void StartProcessingStdin();
	// The path is optional, other switches can be in place of it
	static StringView FindServerConfigPath(const AppConfiguration& config, std::int32_t from);
#endif
	static void WriteCacheDescriptor(StringView path, std::uint64_t currentVersion, std::int64_t animsModified);
	static void SaveEpisodeEnd(const LevelInitialization& levelInit);
	static void SaveEpisodeContinue(const LevelInitialization& levelInit);
	static void ExtractPakFile(StringView pakFile, StringView targetPath);
	// Reads the header of a saved game, `true` if it's of the version this game resumes
	static bool ReadStateHeader(Stream& src);
#if defined(WITH_LEVEL_PACKS)
	static bool IsLevelPackSwitch(StringView arg, bool& takesValue);
	static bool RunLevelPackCommands(const AppConfiguration& config, bool& handled);
#endif
};

#if defined(WITH_LIBRETRO)
/** @brief Returns whether the specified directory contains the original game files */
static bool ContainsOriginalGameFiles(StringView path)
{
	// Same check as `ContentResolver`, the shareware demo ships `AnimsSw.j2a` instead
	return !fs::FindPathCaseInsensitive(fs::CombinePath(path, "Anims.j2a"_s)).empty() ||
		!fs::FindPathCaseInsensitive(fs::CombinePath(path, "AnimsSw.j2a"_s)).empty();
}

/** @brief Returns the game root (the directory containing `Content`) in the directories advertised by the frontend */
static String FindGameRoot(const Backends::LibretroApplication::HostPaths& hostPaths, StringView systemBase)
{
	// Walk up from the loaded file, the frontend can be pointed at any file of the game directory
	if (!hostPaths.Content.empty()) {
		String baseDir = (fs::DirectoryExists(hostPaths.Content) ? hostPaths.Content : String(fs::GetDirectoryName(hostPaths.Content)));
		for (std::int32_t i = 0; i < 3 && !baseDir.empty(); i++) {
			if (fs::DirectoryExists(fs::CombinePath(baseDir, "Content"_s))) {
				return baseDir;
			}
			// `GetDirectoryName()` returns a view into its argument, so it can't be assigned in place
			String parent = fs::GetDirectoryName(baseDir);
			baseDir = Death::move(parent);
		}
	}
	// Frontends that separate engine data from the user's game files keep Content/ (and the
	// generated Cache/) in the core assets directory (Recalbox: core_assets = bios/jazz2)
	if (!hostPaths.CoreAssets.empty() && fs::DirectoryExists(fs::CombinePath(hostPaths.CoreAssets, "Content"_s))) {
		return hostPaths.CoreAssets;
	}
	if (!systemBase.empty() && fs::DirectoryExists(fs::CombinePath(systemBase, "Content"_s))) {
		return systemBase;
	}
	return {};
}

/** @brief Returns the directory with the original game files, `cachePath` is moved along with it */
static String FindSourcePath(const Backends::LibretroApplication::HostPaths& hostPaths, StringView systemBase,
	StringView baseDir, String& cachePath)
{
	// Source/ next to the game content wins (portable layout)
	String sourcePath = fs::CombinePath(baseDir, "Source/"_s);
	if (ContainsOriginalGameFiles(sourcePath)) {
		return sourcePath;
	}
	// The system directory may BE the Source folder (Recalbox: system = the rom's directory, which
	// holds Anims.j2a); the Cache then stays next to Content/ in the game directory
	if (!hostPaths.System.empty() && ContainsOriginalGameFiles(hostPaths.System)) {
		return hostPaths.System;
	}
	// Otherwise fall back to "<system>/jazz2/Source" or ".../Sources", with Cache/ alongside
	if (!systemBase.empty()) {
		for (StringView sourceName : { "Source/"_s, "Sources/"_s }) {
			String systemSource = fs::CombinePath(systemBase, sourceName);
			if (fs::DirectoryExists(systemSource)) {
				cachePath = fs::CombinePath(systemBase, "Cache/"_s);
				return systemSource;
			}
		}
	}
	return sourcePath;
}

/** @brief Locates `Content`, `Source` and `Cache` in the directories advertised by the libretro frontend */
static bool OverridePathsFromHost()
{
	const auto& hostPaths = Backends::theLibretroApplication().GetHostPaths();

	// The frontend may point its system directory straight at the game root, otherwise the
	// "<system>/jazz2" convention applies
	String systemBase;
	if (!hostPaths.System.empty()) {
		systemBase = (fs::DirectoryExists(fs::CombinePath(hostPaths.System, "Content"_s))
			? hostPaths.System : fs::CombinePath(hostPaths.System, "jazz2"_s));
	}

	String baseDir = FindGameRoot(hostPaths, systemBase);
	if (baseDir.empty()) {
		LOGE("Cannot find \"Content\" directory in any of the directories provided by the frontend");
		return false;
	}

	String cachePath = fs::CombinePath(baseDir, "Cache/"_s);
	String sourcePath = FindSourcePath(hostPaths, systemBase, baseDir, cachePath);

	// A libretro core shares its process with the frontend, so the working directory is not the
	// core's to change - absolute paths are used
	ContentResolver::Get().OverridePaths(fs::CombinePath(baseDir, "Content/"_s), sourcePath, cachePath);
	return true;
}
#endif

void GameEventHandler::OnPreInitialize(AppConfiguration& config)
{
	ZoneScopedC(0x888888);

#if defined(WITH_LIBRETRO)
	if (!OverridePathsFromHost()) {
		theApplication().Quit();
		return;
	}
#endif

#if defined(WITH_MULTIPLAYER) && defined(DEDICATED_SERVER)
	constexpr bool isServer = true;
#elif defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX) || (defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT))
	// Allow `/extract-pak` and `/server` only on PC platforms
	bool isServer = false;
	for (std::int32_t i = 0; i < config.GetArgc(); i++) {
		auto arg = config.GetArgv(i);
		if (arg == "/extract-pak"_s && i + 2 < config.GetArgc()) {
#	if defined(DEATH_TRACE) && defined(DEATH_TARGET_WINDOWS)
			// Always attach to console in this case
			theApplication().AttachTraceTarget(Application::ConsoleTarget);
#	endif
			auto pakFile = config.GetArgv(i + 1);
			if (fs::FileExists(pakFile)) {
				ExtractPakFile(pakFile, config.GetArgv(i + 2));
			} else {
				LOGE("\"{}\" not found", pakFile);
			}

			theApplication().Quit();
			return;
		}
#	if defined(WITH_MULTIPLAYER) && (!defined(DEATH_TARGET_WINDOWS) || defined(DEATH_DEBUG))
		if (arg == "/server"_s || arg == "--server"_s) {
			isServer = true;
		}
#	endif
	}
#else
	constexpr bool isServer = false;
#endif

	PreferencesCache::Initialize(config);

	// Write crash memory dumps next to the config file instead of next to the executable
	theApplication().SetCrashDumpDirectory(PreferencesCache::GetDirectory());

#if defined(WITH_ANGELSCRIPT_TOOLS)
	// For editors of scripts (see Sources/Utilities/VSCodeScriptExtension), a tool quits without starting the game
	if (Scripting::LevelScriptLoader::HandleCommandLine(config)) {
		theApplication().Quit();
		return;
	}
#endif

#if defined(WITH_LEVEL_PACKS)
	// Level packs are managed without starting the game, a server goes on afterwards
	bool levelPackCommands = false;
	RunLevelPackCommands(config, levelPackCommands);
	if (levelPackCommands && !isServer) {
		theApplication().Quit();
		return;
	}
#endif

	config.WindowTitle = NCINE_APP_NAME;
	if (isServer) {
		config.WithGraphics = false;
		config.WithAudio = false;
		config.WithVSync = false;
		config.FrameLimit = (std::uint32_t)FrameTimer::FramesPerSecond;

		auto& resolver = ContentResolver::Get();
		resolver.SetHeadless(true);
	} else {
		if (PreferencesCache::MaxFps == PreferencesCache::UseVsync) {
			config.WithVSync = true;
		} else {
			config.WithVSync = false;
			config.FrameLimit = PreferencesCache::MaxFps;
			if (PreferencesCache::MaxFps > 0) {
				LOGI("Frame limit set to {} FPS", PreferencesCache::MaxFps);
			}
		}
#if !defined(DEATH_TARGET_SWITCH) && !defined(DEATH_TARGET_PSP) && !defined(DEATH_TARGET_VITA) && !defined(DEATH_TARGET_WII) && !defined(DEATH_TARGET_WIIU) && !defined(DEATH_TARGET_GAMECUBE) && !defined(DEATH_TARGET_3DS) && !defined(DEATH_TARGET_DREAMCAST) && !defined(DEATH_TARGET_N64) && !defined(DEATH_TARGET_AMIGAOS) && !defined(DEATH_TARGET_DOS) && !defined(DEATH_TARGET_XBOX) && !defined(DEATH_TARGET_XBOX360)
		// Fixed-panel consoles keep the native output resolution (the device pins it); the level viewport
		// aspect-fits the logical view into it, so no explicit override is wanted there (the Amiga and MS-DOS
		// backends also pick their own screen mode, from the performance preset)
		config.Resolution.Set(LevelHandler::DefaultWidth, LevelHandler::DefaultHeight);
#elif defined(DEATH_TARGET_DOS)
		// The screen mode picked in the options, the device takes one by the preset otherwise
		Vector2i screenResolution = PreferencesCache::GetScreenResolutionSize(PreferencesCache::ScreenResolutionOverride);
		if (screenResolution.X > 0 && screenResolution.Y > 0) {
			config.Resolution = screenResolution;
		}
#elif defined(DEATH_TARGET_WIIU)
		// The resolution is left unset, so the window fills SDL's TV display, which wiiu-sdl2 sizes after the
		// console's TV setting (854x480, 1280x720 or 1920x1080). The frame then reaches the TV without scaling,
		// and GX2 scales it to the GamePad.
		config.Fullscreen = false;
		config.Resizable = false;
#endif

#if !defined(DEATH_TARGET_EMSCRIPTEN)
		auto& resolver = ContentResolver::Get();
		config.ShaderCachePath = fs::CombinePath(resolver.GetCachePath(), "Shaders"_s);
#endif

		if (PreferencesCache::PlayStationExtendedSupport) {
			theApplication().EnablePlayStationExtendedSupport(true);
		}

#if defined(WITH_IMGUI)
		config.WithDebugOverlay = true;
#endif
	}
}

void GameEventHandler::OnInitialize()
{
	ZoneScopedC(0x888888);

	OnBeginInitialize();

#if !defined(SHAREWARE_DEMO_ONLY) && !(defined(WITH_MULTIPLAYER) && defined(DEDICATED_SERVER))
	if (PreferencesCache::ResumeOnStart && !ContentResolver::Get().IsHeadless()) {
		LOGI("Resuming last state due to suspended termination");
		PreferencesCache::ResumeOnStart = false;
		PreferencesCache::Save();
		if (HasResumableState()) {
			OnAfterInitialize();
			ResumeSavedState();
			return;
		}
	}
#endif

#if defined(WITH_THREADS) && !defined(DEATH_TARGET_EMSCRIPTEN)
	// If threading support is enabled, refresh cache during intro cinematics and don't allow skip until it's completed
	_isInitializationRunning = true;
	Thread thread([](void* arg) {
		Thread::SetCurrentName("Parallel Initialization");

		auto handler = static_cast<GameEventHandler*>(arg);
		DEATH_ASSERT(handler != nullptr);

		handler->OnAfterInitialize();
#	if defined(WITH_UPDATE_CHECK)
		handler->CheckUpdates();
#	endif
		handler->_isInitializationRunning = false;
	}, this);
#else
	OnAfterInitialize();
#	if defined(WITH_UPDATE_CHECK)
	CheckUpdates();
#	endif
#endif

#if defined(WITH_MULTIPLAYER) && defined(DEDICATED_SERVER)
	const AppConfiguration& config = theApplication().GetAppConfiguration();
	RunDedicatedServer(FindServerConfigPath(config, 0));
#else
#	if defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX) || defined(DEATH_TARGET_AMIGAOS) || defined(DEATH_TARGET_DOS) || (defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT))
	const AppConfiguration& config = theApplication().GetAppConfiguration();
#		if defined(WITH_EDITOR)
	// Checked first, because a level file given to it would otherwise be played
	for (std::int32_t i = 0; i < config.GetArgc(); i++) {
		if (config.GetArgv(i) == "/edit"_s) {
			Editor::EditorInitialization editorInit;
			if (i + 1 < config.GetArgc()) {
				StringView target = config.GetArgv(i + 1);
				String ext = (target.size() > 4 ? String(target.suffix(target.end() - 4)) : String());
				StringUtils::lowercaseInPlace(ext);
				if (ext == ".j2l"_s) {
					editorInit.FilePath = target;
				} else if (target.hasPrefix('/')) {
					// Another switch, nothing to open
				} else {
					editorInit.LevelName = target;
					StringUtils::lowercaseInPlace(editorInit.LevelName);
					if (!editorInit.LevelName.contains('/')) {
						editorInit.LevelName = "unknown/"_s + editorInit.LevelName;
					}
				}
			}
			WaitForVerify();
			OpenEditor(Death::move(editorInit));
			return;
		}
	}
#		endif
	for (std::int32_t i = 0; i < config.GetArgc(); i++) {
		auto arg = config.GetArgv(i);
		if (arg.size() > 4) {
			String ext = arg.suffix(arg.end() - 4);
			StringUtils::lowercaseInPlace(ext);
			if (ext == ".j2l"_s) {
				auto fileName = fs::GetFileNameWithoutExtension(arg);
				String levelName = "unknown/"_s + fileName;
				StringUtils::lowercaseInPlace(levelName);

				WaitForVerify();
				if (ContentResolver::Get().LevelExists(levelName)) {
					LevelInitialization levelInit(levelName, (GameDifficulty)((std::int32_t)GameDifficulty::Normal),
						PreferencesCache::EnableReforgedGameplay, false, PlayerType::Jazz);

					ChangeLevel(Death::move(levelInit));
					return;
				}
			}
		}
#		if defined(DEATH_DEBUG)
		if (arg == "/level"_s && i + 1 < config.GetArgc()) {
			String levelName = config.GetArgv(i + 1);
			StringUtils::lowercaseInPlace(levelName);
			if (!levelName.contains('/')) {
				levelName = "unknown/"_s + levelName;
			}
			if (!levelName.contains("/:"_s)) { // Don't allow special targets starting with ':'
				LevelInitialization levelInit(levelName, (GameDifficulty)((std::int32_t)GameDifficulty::Normal),
					PreferencesCache::EnableReforgedGameplay, true, PlayerType::Jazz);

				WaitForVerify();
				ChangeLevel(Death::move(levelInit));
				return;
			}
		}
#			if defined(WITH_EDITOR) && defined(WITH_EDITOR_TESTS)
		if (arg == "/editor-selftest"_s) {
			WaitForVerify();
			// With "--unit" only the tests that need no game data, otherwise the levels of a directory too
			StringView option = (i + 1 < config.GetArgc() ? config.GetArgv(i + 1) : StringView());
			bool success = (option == "--unit"_s ? Editor::EditorSelfTest::RunUnit() : Editor::EditorSelfTest::Run(option));
			LOGI("Editor self-test {}", success ? "succeeded" : "FAILED");
			theApplication().Quit();
			return;
		}
#			endif
#		endif
#		if defined(WITH_MULTIPLAYER)
		if ((arg == "/connect"_s || arg == "--connect"_s || arg == "-c"_s) && i + 1 < config.GetArgc()) {
			auto endpoint = config.GetArgv(i + 1);
			if (!endpoint.empty()) {
				WaitForVerify();
				SetStateHandler(std::make_shared<LoadingHandler>(this, true));
				ConnectToServer(endpoint, NetworkManagerBase::DefaultPort, (i + 2 < config.GetArgc() ? config.GetArgv(i + 2) : ""_s));
				return;
			}
		}
#			if (!defined(DEATH_TARGET_WINDOWS) || defined(DEATH_DEBUG)) && defined(WITH_THREADS) && !defined(DEATH_TARGET_EMSCRIPTEN)
		else if (arg == "/server"_s || arg == "--server"_s) {
			RunDedicatedServer(FindServerConfigPath(config, i + 1));
			return;
		}
#			endif
#		endif
	}
#	endif

#	if defined(WITH_THREADS) && !defined(DEATH_TARGET_EMSCRIPTEN)
	SetStateHandler(std::make_shared<Cinematics>(this, "intro"_s, [](IRootController* root, bool endOfStream) mutable {
		if ((root->GetFlags() & Flags::IsVerified) == Flags::IsVerified) {
			root->GoToMainMenu(endOfStream);
		} else if (!endOfStream) {
			// Parallel initialization is not done yet, don't allow to skip the intro video
			return false;
		} else {
			// The intro video is over, show loading screen instead
			root->InvokeAsync([root]() {
				static_cast<GameEventHandler*>(root)->SetStateHandler(std::make_shared<LoadingHandler>(root, false, [](IRootController* root) {
					if ((root->GetFlags() & Flags::IsVerified) == Flags::IsVerified) {
						root->GoToMainMenu(true);
						return true;
					}
					return false;
				}));
			});
		}

		return true;
	}));
#	else
	SetStateHandler(std::make_shared<Cinematics>(this, "intro"_s, [](IRootController* root, bool endOfStream) {
		root->GoToMainMenu(endOfStream);
		return true;
	}));
#	endif

	Vector2i viewSize;
	if (_currentHandler != nullptr) {
		viewSize = _currentHandler->GetViewSize();
	}

	Vector2i res = theApplication().GetResolution();
	LOGI("Rendering resolution: {}x{} ({}x{})", res.X, res.Y, viewSize.X, viewSize.Y);
#endif
}

void GameEventHandler::OnBeginFrame()
{
#if defined(WITH_POLLED_NETWORKING)
	// No network thread, packets received since the last frame are dispatched here
	if (_networkManager != nullptr) {
		_networkManager->Poll();
	}
	ServerDiscovery::PollAll();
#endif

	{
		// Every access to the queue has to be under the lock, including the emptiness check and the final removal:
		// `InvokeAsync()` is called from the network thread on every received packet, so an unsynchronized read or
		// write here races with its `emplace_back()`
#if defined(WITH_THREADS)
		std::unique_lock<std::mutex> lock(_pendingCallbacksLock);
#endif
		if (!_pendingCallbacks.empty()) {
			ZoneScopedNC("Pending callbacks", 0x888888);

			std::weak_ptr<void> emptyRef;
			Function<void()> callbackFunc;
			std::size_t i = 0;
#if defined(WITH_MULTIPLAYER)
			// Clients can send packets faster than a slow server handles them, the frame has to go on anyway. Only what was
			// added since the frame began is limited, the rest can also load a level, which takes much longer.
			constexpr float MaxCallbacksTimeMs = 100.0f;
			std::size_t initialCount = _pendingCallbacks.size();
			TimeStamp startTime;
#endif

			while (true) {
				if (i >= _pendingCallbacks.size()) {
					// The queue is emptied under the same lock acquisition that observed it as drained, otherwise
					// a callback appended in between would be destroyed without ever being invoked - and a growing
					// `emplace_back()` frees the old buffer this would be walking
					_pendingCallbacks.clear();
					break;
				}
#if defined(WITH_MULTIPLAYER)
				if (i == initialCount) {
					startTime = TimeStamp::Now();
				} else if DEATH_UNLIKELY(i > initialCount && startTime.GetMillisecondsSince() > MaxCallbacksTimeMs) {
					// The rest is left for the next frame
					_pendingCallbacks.erase(_pendingCallbacks.begin(), _pendingCallbacks.begin() + i);
					break;
				}
#endif

				auto& callback = _pendingCallbacks[i];
				auto& callbackRef = callback.first();
				// Invoke the callback only if it has no corresponding reference or the reference is still alive
				if (!callbackRef.expired() || !(callbackRef.owner_before(emptyRef) || emptyRef.owner_before(callbackRef))) {
					callbackFunc = Death::move(callback.second());
				} else {
					LOGW("Deferred callback dropped due to dead reference");
					i++;
					continue;
				}

				// Callback cannot be invoked under the lock, because it can invoke another callback and it would cause
				// deadlock - the index is revalidated on the next iteration, because it can also grow the queue
#if defined(WITH_THREADS)
				lock.unlock();
#endif
				callbackFunc();
				callbackFunc = nullptr;
#if defined(WITH_THREADS)
				lock.lock();
#endif
				i++;
			}
		}
	}

#if defined(WITH_ANGELSCRIPT_DEBUGGER)
	Scripting::ScriptDebugger::Poll();
#endif

	// Null until the first queued callback installs a handler - see the note above OnKeyPressed()
	if (_currentHandler != nullptr) {
		_currentHandler->OnBeginFrame();
	}

#if defined(WITH_ADMIN_PANEL)
	if (_adminPanel != nullptr) {
		_adminPanel->OnBeginFrame(theApplication().GetTimeMult());
		if (_adminPanel->IsClosed()) {
			_adminPanel = nullptr;
		}
	}
	// A menu of a player can be shown also without the window of the panel, and that can be next to the game
	if (_wasCursorNeeded != IsCursorNeededByAdministration()) {
		_wasCursorNeeded = !_wasCursorNeeded;
		ApplyCursorPolicy();
	}
#endif
}

void GameEventHandler::OnPostUpdate()
{
	if (_currentHandler == nullptr) {
		return;
	}

	_currentHandler->OnEndFrame();

#if defined(WITH_POLLED_NETWORKING)
	if (_networkManager != nullptr) {
		_networkManager->Flush();
	}
#endif

	if (_backInvokedTimeLeft > 0) {
		_backInvokedTimeLeft--;
		if (_backInvokedTimeLeft <= 0) {
			KeyboardEvent event{};
			event.Sym = Keys::Back;
			_currentHandler->OnKeyReleased(event);
		}
	}
}

void GameEventHandler::OnResizeWindow(std::int32_t width, std::int32_t height)
{
	// Resolution was changed, all viewports have to be recreated
	Viewport::GetChain().clear();

	Vector2i viewSize;
	if (_currentHandler != nullptr) {
		_currentHandler->OnInitializeViewport(width, height);
		viewSize = _currentHandler->GetViewSize();
	}
#if defined(WITH_ADMIN_PANEL)
	if (_adminPanel != nullptr) {
		_adminPanel->OnInitializeViewport();
	}
#endif

#if defined(NCINE_HAS_WINDOWS)
	PreferencesCache::EnableFullscreen = theApplication().GetGfxDevice().IsFullscreen();
#endif

	LOGI("Rendering resolution: {}x{} ({}x{})", width, height, viewSize.X, viewSize.Y);
}

void GameEventHandler::OnShutdown()
{
	ZoneScopedC(0x888888);

#if defined(WITH_ADMIN_PANEL)
	_adminPanel = nullptr;
#endif
#if defined(DEATH_TARGET_ANDROID)
	ApplyActivityIcon();
#endif

#if defined(DEATH_TARGET_WIIU) && !defined(SHAREWARE_DEMO_ONLY)
	// Closing the software from the HOME menu ends the game while it's suspended, and OnSuspend() already saved the
	// level to resume on the next start. The user chose to close it, so the next start opens the main menu instead,
	// which still offers the saved level as "Continue"
	if (PreferencesCache::ResumeOnStart) {
		PreferencesCache::ResumeOnStart = false;
		PreferencesCache::Save();
	}
#endif

#if defined(WITH_MULTIPLAYER)
	// The network manager has to go down first, because `Dispose()` joins the network thread and the callbacks
	// running on it reach the current handler through `_currentHandler` - resetting it any earlier both races
	// with that (a `std::shared_ptr` is not safe against a concurrent read and write of the same instance) and
	// can destroy the handler while a packet is still being processed on it
	if (_networkManager != nullptr) {
		_networkManager->Dispose();
		_networkManager = nullptr;
		_streamedAsset = nullptr;
	}
#endif
	_currentHandler = nullptr;
#if defined(WITH_MULTIPLAYER)
	// Drops the last reference the network side was holding, so the handler is actually destroyed here
	RefreshNetworkLevelHandler();
#endif

	if ((_flags & Flags::IsInitialized) == Flags::IsInitialized) {
		ContentResolver::Get().Release();
	}

#if defined(WITH_ANGELSCRIPT_DEBUGGER)
	Scripting::ScriptDebugger::Stop();
#endif

#if defined(WITH_THREADS) && !defined(DEATH_TARGET_EMSCRIPTEN)
	// The thread started in OnInitialize() uses this object and everything that is about to be released
	for (std::int32_t i = 0; _isInitializationRunning; i++) {
#	if (defined(DEATH_TARGET_ANDROID) || defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX) || defined(DEATH_TARGET_WINDOWS)) && !defined(WITH_LIBRETRO)
		if (i >= 20) {
			// It could convert the original files for a while, what isn't finished is converted by the next start
			LOGI("Exiting without waiting for the end of initialization");
			std::_Exit(0);
		}
#	endif
		Thread::Sleep(50);
	}
#endif
}

void GameEventHandler::OnSuspend()
{
	if (_currentHandler != nullptr) {
		_currentHandler->OnSuspend();
	}

#if !defined(SHAREWARE_DEMO_ONLY)
	if (SaveCurrentStateIfAny()) {
		PreferencesCache::ResumeOnStart = true;
		PreferencesCache::Save();
	}
#endif

#if defined(DEATH_TARGET_ANDROID)
	ApplyActivityIcon();
#endif
}

void GameEventHandler::OnResume()
{
#if defined(DEATH_TARGET_ANDROID)
	if (Backends::AndroidJniWrap_Activity::HasExternalStoragePermission()) {
		_flags |= Flags::HasExternalStoragePermissionOnResume;
	} else {
		_flags &= ~Flags::HasExternalStoragePermissionOnResume;
	}
#endif

#if !defined(SHAREWARE_DEMO_ONLY)
	PreferencesCache::ResumeOnStart = false;
	PreferencesCache::Save();
#endif
}

void GameEventHandler::OnBackInvoked()
{
	if (_currentHandler != nullptr && _backInvokedTimeLeft <= 0) {
		// The back button needs to be pressed for at least 2 frames
		_backInvokedTimeLeft = 2;

		KeyboardEvent event{};
#if defined(WITH_ADMIN_PANEL)
		if (_adminPanel != nullptr) {
			event.Sym = Keys::Escape;
			_adminPanel->GetInput().OnKeyPressed(event);
			return;
		}
#endif
		event.Sym = Keys::Back;
		_currentHandler->OnKeyPressed(event);
	}
}

// There is a window at startup where the main loop is already running and no state handler exists yet: every
// path that loads something first defers `SetStateHandler()` through `InvokeAsync()`, and a queued callback
// only runs at the pending-callback pump in @ref GameEventHandler::OnBeginFrame(). Events are processed
// BEFORE the update in a frame, so a key press arriving in that first step reached a null handler and
// crashed. The frame callbacks are guarded on the same grounds - `OnBeginFrame()` survives only because the
// callback that installs the handler runs earlier in that same function, which is incidental.
void GameEventHandler::OnKeyPressed(const KeyboardEvent& event)
{
#if defined(NCINE_HAS_WINDOWS)
	// Allow F11 and Alt+Enter to switch fullscreen
	// TODO: Don't override F11 in web browser with newer version of `contrib.glfw3`
	if (event.Sym == Keys::F11 || (event.Sym == Keys::Return && (event.Mod & KeyMod::Mask) == KeyMod::LAlt)) {
#	if defined(DEATH_TARGET_WINDOWS_RT)
		// Xbox is always fullscreen
		if (Environment::CurrentDeviceType == DeviceType::Xbox) {
			return;
		}
#	endif
		PreferencesCache::EnableFullscreen = !PreferencesCache::EnableFullscreen;
		theApplication().GetGfxDevice().SetResolution(PreferencesCache::EnableFullscreen);
		ApplyCursorPolicy();
		return;
	}
#endif

#if defined(WITH_ADMIN_PANEL)
	if (IsInputTakenByAdministration(false)) {
		_adminPanel->GetInput().OnKeyPressed(event);
		return;
	}
#endif
	if (_currentHandler != nullptr) {
		_currentHandler->OnKeyPressed(event);
	}
}

void GameEventHandler::OnKeyReleased(const KeyboardEvent& event)
{
#if defined(WITH_ADMIN_PANEL)
	if (_adminPanel != nullptr) {
		_adminPanel->GetInput().OnKeyReleased(event);
	}
#endif
	// Always, a key could be pressed before the panel was opened
	if (_currentHandler != nullptr) {
		_currentHandler->OnKeyReleased(event);
	}
}

void GameEventHandler::OnTextInput(const TextInputEvent& event)
{
#if defined(WITH_ADMIN_PANEL)
	if (IsInputTakenByAdministration(false)) {
		_adminPanel->GetInput().OnTextInput(event);
		return;
	}
#endif
	if (_currentHandler != nullptr) {
		_currentHandler->OnTextInput(event);
	}
}

void GameEventHandler::OnTouchEvent(const TouchEvent& event)
{
#if defined(NCINE_HAS_TOUCH_CONTROLS)
#	if defined(WITH_ADMIN_PANEL)
	if (IsInputTakenByAdministration(false)) {
		_adminPanel->GetInput().OnTouchEvent(event);
		return;
	}
#	endif
	if (_currentHandler != nullptr) {
		_currentHandler->OnTouchEvent(event);
	}
#else
	// The platform's touch device is not played on (see `NCINE_HAS_TOUCH_CONTROLS` in "Main.h"); the input
	// backends already drop these, this only keeps a backend that doesn't from reaching the state handlers
	static_cast<void>(event);
#endif
}

void GameEventHandler::OnMouseDown(const MouseEvent& event)
{
#if defined(WITH_ADMIN_PANEL)
	if (_adminPanel != nullptr) {
		// Outside of the panel, players can still be clicked and the view moved, a menu that is shown is closed by it too
		bool takesPointer = (event.WindowId != 0 || _adminPanel->TakesPointer());
		_adminPanel->GetInput().OnMouseDown(event);
		if (takesPointer) {
			return;
		}
	}
#endif
	if (_currentHandler != nullptr) {
		_currentHandler->OnMouseDown(event);
	}
}

void GameEventHandler::OnMouseUp(const MouseEvent& event)
{
#if defined(WITH_ADMIN_PANEL)
	if (_adminPanel != nullptr) {
		_adminPanel->GetInput().OnMouseUp(event);
	}
#endif
	// Always, a button pressed over the level can be released over the panel
	if (_currentHandler != nullptr) {
		_currentHandler->OnMouseUp(event);
	}
}

void GameEventHandler::OnMouseMove(const MouseState& state)
{
#if defined(WITH_ADMIN_PANEL)
	if (_adminPanel != nullptr) {
		_adminPanel->GetInput().OnMouseMove(state);
	}
#endif
	// The level is only in the main window
	if (_currentHandler != nullptr && state.WindowId == 0) {
		_currentHandler->OnMouseMove(state);
	}
}

bool GameEventHandler::OnQuitRequest()
{
	return (_currentHandler == nullptr || _currentHandler->OnQuitRequest());
}

void GameEventHandler::OnMouseWheel(const ScrollEvent& event)
{
#if defined(WITH_ADMIN_PANEL)
	if (_adminPanel != nullptr && (event.WindowId != 0 || _adminPanel->TakesPointer() || _adminPanel->GetInput().IsScaleChangedByWheel())) {
		_adminPanel->GetInput().OnMouseWheel(event);
		return;
	}
#endif
	if (_currentHandler != nullptr) {
		_currentHandler->OnMouseWheel(event);
	}
}

void GameEventHandler::ApplyCursorPolicy()
{
#if defined(NCINE_HAS_WINDOWS)
	IStateHandler::CursorPolicy policy = (_currentHandler != nullptr ? _currentHandler->GetCursorPolicy() : IStateHandler::CursorPolicy::Default);
#	if defined(WITH_ADMIN_PANEL)
	if (IsCursorNeededByAdministration()) {
		policy = IStateHandler::CursorPolicy::Visible;
	}
#	endif
	bool visible;
	switch (policy) {
		case IStateHandler::CursorPolicy::Visible: visible = true; break;
		case IStateHandler::CursorPolicy::Hidden: visible = false; break;
		default: visible = !PreferencesCache::EnableFullscreen; break;
	}
#	if defined(DEATH_TARGET_WINDOWS_RT)
	// Xbox is always fullscreen and has no mouse
	if (Environment::CurrentDeviceType == DeviceType::Xbox) {
		visible = false;
	}
#	endif
	theApplication().GetInputManager().SetCursor(visible ? IInputManager::Cursor::Arrow : IInputManager::Cursor::Hidden);
#endif
}

void GameEventHandler::InvokeAsync(Function<void()>&& callback)
{
	DEATH_DEBUG_ASSERT(callback, "callback cannot be empty", );

#if defined(WITH_THREADS)
	std::unique_lock<std::mutex> lock(_pendingCallbacksLock);
#endif
	_pendingCallbacks.emplace_back(std::weak_ptr<void>{}, Death::move(callback));
}

void GameEventHandler::InvokeAsync(std::weak_ptr<void> reference, Function<void()>&& callback)
{
	DEATH_DEBUG_ASSERT(callback, "callback cannot be empty", );

#if defined(WITH_THREADS)
	std::unique_lock<std::mutex> lock(_pendingCallbacksLock);
#endif
	_pendingCallbacks.emplace_back(Death::move(reference), Death::move(callback));
}

void GameEventHandler::GoToMainMenu(bool afterIntro)
{
	InvokeAsync([this, afterIntro]() {
		ZoneScopedNC("GameEventHandler::GoToMainMenu", 0x888888);

		LOGI("Going to main menu");

#if defined(WITH_MULTIPLAYER)
		if (_networkManager != nullptr) {
			_networkManager->Dispose();
			_networkManager = nullptr;
			_streamedAsset = nullptr;
		}
#endif
		InGameConsole::Clear();
		if (auto* mainMenu = runtime_cast<Menu::MainMenu>(_currentHandler.get())) {
			mainMenu->Reset();
		} else {
			// Coming from a level (or the intro), so its assets go before the menu's are loaded
			ReleasePreviousHandler();
			SetStateHandler(std::make_shared<Menu::MainMenu>(this, afterIntro));
		}
	});
}

#if defined(WITH_EDITOR)
void GameEventHandler::OpenEditor(Editor::EditorInitialization&& editorInit)
{
	InvokeAsync([this, editorInit = Death::move(editorInit)]() mutable {
		ZoneScopedNC("GameEventHandler::OpenEditor", 0x888888);

		LOGI("Opening level editor");

#	if defined(WITH_MULTIPLAYER)
		if (_networkManager != nullptr) {
			_networkManager->Dispose();
			_networkManager = nullptr;
			_streamedAsset = nullptr;
		}
#	endif
		ReleasePreviousHandler();
		InGameConsole::Clear();

		auto session = std::make_shared<Editor::EditorSession>(this);
		if (!session->Initialize(editorInit)) {
			auto mainMenu = std::make_shared<Menu::MainMenu>(this, false);
			mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot open the level in the editor!\f[/c]\n\n\nMake sure all necessary files\nare accessible and try it again."), true);
			SetStateHandler(Death::move(mainMenu));
			return;
		}
		SetStateHandler(Death::move(session));
	});
}
#endif

void GameEventHandler::ChangeLevel(LevelInitialization&& levelInit)
{
	InvokeAsync([this, levelInit = Death::move(levelInit)]() mutable {
		ZoneScopedNC("GameEventHandler::ChangeLevel", 0x888888);

		// Release the outgoing handler, and everything it was the last owner of, BEFORE the incoming one
		// starts loading. The resource cache is mark-and-sweep - BeginLoading() only clears the Referenced
		// flags and EndLoading() frees what stayed unmarked - so the old and the new set would otherwise both
		// be resident for the whole load. That peak is what a main menu -> level transition cannot fit into
		// the Dreamcast's 16 MB. The handler is destroyed first because the sweep must not run while it is
		// still using its resources, and the viewport chain has to let go of its viewports before that.
#if defined(WITH_MULTIPLAYER)
		String previousLevelName;
		if (auto previousLevelHandler = runtime_cast<MpLevelHandler>(_currentHandler)) {
			previousLevelName = previousLevelHandler->GetLevelName();
		}
#endif
		ReleasePreviousHandler();

		auto p = levelInit.LevelName.partition('/');
		auto levelName = (!p[2].empty() ? p[2] : p[0]);

		std::shared_ptr<IStateHandler> newHandler;
		if (levelInit.LevelName.empty()) {
			// Next level not specified, so show main menu
#if defined(WITH_MULTIPLAYER)
			if (QuitIfDedicatedServer(levelInit.LevelName)) {
				return;
			}
#endif
			InGameConsole::Clear();
			newHandler = std::make_shared<Menu::MainMenu>(this, false);
#if defined(WITH_MULTIPLAYER)
			// TODO: This should show some server console instead of exiting
			if (_networkManager != nullptr) {
				LOGW("Failed to load level \"{}\", disposing network manager", levelInit.LevelName);

				_networkManager->Dispose();
				_networkManager = nullptr;
				_streamedAsset = nullptr;
			}
#endif
		} else if (levelName == ":end"_s) {
			// End of episode
			SaveEpisodeEnd(levelInit);

			auto& resolver = ContentResolver::Get();
			std::optional<Episode> lastEpisode = resolver.GetEpisode(levelInit.LastEpisodeName);
			if (lastEpisode) {
				// Redirect to next episode
				if (std::optional<Episode> nextEpisode = resolver.GetEpisode(lastEpisode->NextEpisode)) {
					levelInit.LevelName = lastEpisode->NextEpisode + '/' + nextEpisode->FirstLevel;

					p = levelInit.LevelName.partition('/');
					levelName = (!p[2].empty() ? p[2] : p[0]);
				}
			}

			if (levelName != ":end"_s) {
				if (!SetLevelHandler(levelInit)) {
#if defined(WITH_MULTIPLAYER)
					if (QuitIfDedicatedServer(levelInit.LevelName)) {
						return;
					}
#endif
					InGameConsole::Clear();
					auto mainMenu = std::make_shared<Menu::MainMenu>(this, false);
					mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot load specified level!\f[/c]\n\n\nMake sure all necessary files\nare accessible and try it again."), true);
					newHandler = Death::move(mainMenu);
#if defined(WITH_MULTIPLAYER)
					// TODO: This should show some server console instead of exiting
					if (_networkManager != nullptr) {
						LOGW("Failed to load level \"{}\", disposing network manager", levelInit.LevelName);

						_networkManager->Dispose();
						_networkManager = nullptr;
						_streamedAsset = nullptr;
					}
#endif
				}
			} else {
#if defined(WITH_MULTIPLAYER)
				if (QuitIfDedicatedServer(levelInit.LevelName)) {
					return;
				}
#endif
				HandleEndOfGame(levelInit, false);
#if defined(WITH_MULTIPLAYER)
				// TODO: This should show some server console instead of exiting
				if (_networkManager != nullptr) {
					LOGW("Failed to load level \"{}\", disposing network manager", levelInit.LevelName);

					_networkManager->Dispose();
					_networkManager = nullptr;
					_streamedAsset = nullptr;
				}
#endif
			}
		} else if (levelName == ":credits"_s) {
			// End of game
			SaveEpisodeEnd(levelInit);

#if defined(WITH_MULTIPLAYER)
			if (QuitIfDedicatedServer(levelInit.LevelName)) {
				return;
			}
			// The game is over for everybody, the others would wait on a server without a level
			if (_networkManager != nullptr) {
				_networkManager->Dispose();
				_networkManager = nullptr;
				_streamedAsset = nullptr;
			}
#endif
			newHandler = std::make_shared<Cinematics>(this, "ending"_s, [levelInit = Death::move(levelInit)](IRootController* root, bool endOfStream) mutable {
				auto* _this = static_cast<GameEventHandler*>(root);
				_this->InvokeAsync([_this, levelInit = Death::move(levelInit)]() {
					_this->HandleEndOfGame(levelInit, false);
				});
				return true;
			});
		} else if (levelName == ":gameover"_s) {
			// Player died
			HandleEndOfGame(levelInit, true);
#if defined(WITH_MULTIPLAYER)
			// A local cooperation game-over ends the match, so dispose the socket-less local server like the other
			// terminal paths (":end"/":credits"). Online sessions never produce ":gameover", and this is guarded on
			// the Local state so it never touches a real client/server connection.
			if (_networkManager != nullptr && _networkManager->GetState() == NetworkState::Local) {
				_networkManager->Dispose();
				_networkManager = nullptr;
				_streamedAsset = nullptr;
			}
#endif
		} else {
			SaveEpisodeContinue(levelInit);

#if defined(SHAREWARE_DEMO_ONLY)
			// Check if specified episode is unlocked, used only if compiled with SHAREWARE_DEMO_ONLY
			bool isEpisodeLocked = (p[0] == "unknown"_s) || !PreferencesCache::IsEpisodeUnlocked(p[0]);

			if (isEpisodeLocked) {
				newHandler = std::make_shared<Menu::MainMenu>(this, false);
			} else
#endif
			{
				if (!SetLevelHandler(levelInit)) {
#if defined(WITH_MULTIPLAYER)
					if (ReturnToPreviousLevel(levelInit, previousLevelName) || QuitIfDedicatedServer(levelInit.LevelName)) {
						return;
					}
#endif
					InGameConsole::Clear();
					auto mainMenu = std::make_shared<Menu::MainMenu>(this, false);
					mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot load specified level!\f[/c]\n\n\nMake sure all necessary files\nare accessible and try it again."), true);
					newHandler = Death::move(mainMenu);
#if defined(WITH_MULTIPLAYER)
					// TODO: This should show some server console instead of exiting
					if (_networkManager != nullptr) {
						LOGW("Failed to load level \"{}\", disposing network manager", levelInit.LevelName);

						_networkManager->Dispose();
						_networkManager = nullptr;
						_streamedAsset = nullptr;
					}
#endif
				}
			}
		}

		if (newHandler != nullptr) {
			SetStateHandler(Death::move(newHandler));
		}
	});
}

bool GameEventHandler::HasResumableState() const
{
#if !defined(NCINE_HAS_RESUMABLE_STATE)
	// Nowhere to have written one (see NCINE_HAS_RESUMABLE_STATE); saying so here is what keeps the menu
	// from offering to continue, and what keeps the serializer out of the build
	return false;
#else
	auto configDir = PreferencesCache::GetDirectory();
	auto s = fs::Open(fs::CombinePath(configDir, StateFileName), FileAccess::Read);
	return (*s && ReadStateHeader(*s));
#endif
}

bool GameEventHandler::ReadStateHeader(Stream& src)
{
	std::uint64_t signature = src.ReadValueAsLE<std::uint64_t>();
	std::uint8_t fileType = src.ReadValue<std::uint8_t>();
	std::uint16_t version = src.ReadValueAsLE<std::uint16_t>();
	// An older saved game doesn't fit the levels and objects of this version anymore
	return (signature == 0x2095A59FF0BFBBEF && fileType == ContentFileType::State && version == StateVersion);
}

void GameEventHandler::ResumeSavedState()
{
#if defined(NCINE_HAS_RESUMABLE_STATE)
	auto configDir = PreferencesCache::GetDirectory();
	ResumeStateFromStream(fs::Open(fs::CombinePath(configDir, StateFileName), FileAccess::Read));
#endif
}

void GameEventHandler::ResumeStateFromStream(std::shared_ptr<Stream> src)
{
	InvokeAsync([this, src = Death::move(src)]() {
		ZoneScopedNC("GameEventHandler::ResumeSavedState", 0x888888);

		LOGI("Resuming saved state...");

		auto& s = src;
		if (s != nullptr && *s && ReadStateHeader(*s)) {
			DeflateStream uc(*s);

			// 0 = single player or a classic local session, 1 = local splitscreen cooperation
			std::uint8_t sessionKind = uc.ReadValue<std::uint8_t>();

			std::shared_ptr<LevelHandler> levelHandler;
#if defined(WITH_MULTIPLAYER)
			if (sessionKind == 1) {
				// Local splitscreen cooperation resumes back into a local MpLevelHandler
				auto serverConfig = NetworkManager::CreateDefaultServerConfiguration();
				serverConfig.GameMode = MpGameMode::Cooperation;
				serverConfig.MinPlayerCount = 1;
				serverConfig.PreGameSecs = 0;
				// The playlist is the one of the server
				serverConfig.Playlist.clear();
				serverConfig.PlaylistIndex = -1;
				// There is no server to restrict anything in a local session, so the local preference decides alone
				serverConfig.AllowLedgeClimb = PreferencesCache::EnableLedgeClimb;

				_networkManager = std::make_unique<NetworkManager>();
				_networkManager->CreateLocalServer(this, Death::move(serverConfig));

				levelHandler = std::make_shared<MpLevelHandler>(this,
					_networkManager.get(), MpLevelHandler::LevelState::InitialUpdatePending);
			} else
#endif
			{
				levelHandler = std::make_shared<LevelHandler>(this);
			}

			if (levelHandler->Initialize(uc)) {
				SetStateHandler(Death::move(levelHandler));
				return;
			}
		}

		InGameConsole::Clear();
		auto mainMenu = std::make_shared<Menu::MainMenu>(this, false);
		mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot resume saved state!\f[/c]\n\n\nMake sure all necessary files\nare accessible and try it again."), true);
		SetStateHandler(Death::move(mainMenu));
	});
}

bool GameEventHandler::SaveStateToStream(Stream& dest)
{
#if !defined(NCINE_HAS_RESUMABLE_STATE)
	static_cast<void>(dest);
	return false;
#else
	auto* levelHandler = runtime_cast<LevelHandler>(_currentHandler.get());
	if (levelHandler == nullptr || !levelHandler->IsLocalSession()) {
		return false;
	}

	dest.WriteValueAsLE<std::uint64_t>(0x2095A59FF0BFBBEF);	// Signature
	dest.WriteValue<std::uint8_t>(ContentFileType::State);
	dest.WriteValueAsLE<std::uint16_t>(StateVersion);

	bool serialized;
	{
		DeflateWriter co(dest);
		// Session kind: 0 = single player / classic local session, 1 = local splitscreen multiplayer
		// (cooperative). Read back in ResumeSavedState() to recreate the matching level handler.
		std::uint8_t sessionKind = 0;
#if defined(WITH_MULTIPLAYER)
		if (runtime_cast<MpLevelHandler>(levelHandler) != nullptr) {
			sessionKind = 1;
		}
#endif
		co.WriteValue<std::uint8_t>(sessionKind);
		serialized = levelHandler->SerializeResumableToStream(co);
	}
	return serialized;
#endif
}

#if defined(WITH_LIBRETRO)
bool GameEventHandler::OnSaveState(Stream& dest)
{
	return SaveStateToStream(dest);
}

bool GameEventHandler::OnLoadState(std::shared_ptr<Stream> src)
{
	// The frontend expects an immediate answer, so validate the signature here - the level itself
	// is reloaded asynchronously, on one of the next frames
	if (src == nullptr || !*src || src->GetSize() < (std::int64_t)sizeof(std::uint64_t)) {
		return false;
	}
	std::uint64_t signature = src->ReadValueAsLE<std::uint64_t>();
	if (signature != 0x2095A59FF0BFBBEF || src->GetSize() < 11) {
		return false;
	}
	src->Seek(0, SeekOrigin::Begin);

	ResumeStateFromStream(Death::move(src));
	return true;
}
#endif

bool GameEventHandler::SaveCurrentStateIfAny()
{
	ZoneScopedNC("GameEventHandler::SaveCurrentStateIfAny", 0x888888);
#if !defined(NCINE_HAS_RESUMABLE_STATE)
	return false;
#else
	if (auto* levelHandler = runtime_cast<LevelHandler>(_currentHandler.get())) {
		if (levelHandler->IsLocalSession()) {
			auto configDir = PreferencesCache::GetDirectory();
			auto statePath = fs::CombinePath(configDir, StateFileName);
#if defined(DEATH_TARGET_DREAMCAST)
			// A memory card file is listed by the description inside it rather than by its name, and one
			// without a description is listed as unusable data
			PreferencesCache::DescribeNextMemoryCardFile("Jazz2 Saved Game"_s, "Jazz2 Resurrection - Saved Game"_s);
#elif defined(DEATH_TARGET_GAMECUBE)
			PreferencesCache::DescribeNextMemoryCardFile("Jazz² Resurrection"_s, "Saved game"_s);
#endif
			auto s = fs::Open(statePath, FileAccess::Write);
			if (*s) {
				if (!SaveStateToStream(*s)) {
					// The current session can't be resumed (e.g. a competitive local multiplayer mode); don't leave
					// a partial state file behind that would offer a broken "Continue" on the next launch
					s = nullptr;
					fs::RemoveFile(statePath);
					return false;
				}
				return true;
			}
		}
	}

	return false;
#endif
}

void GameEventHandler::RemoveResumableStateIfAny()
{
#if defined(NCINE_HAS_RESUMABLE_STATE)
	auto configDir = PreferencesCache::GetDirectory();
	auto path = fs::CombinePath(configDir, StateFileName);
	if (fs::FileExists(path)) {
		fs::RemoveFile(path);
	}
#endif
}

#if defined(DEATH_TARGET_ANDROID)
void GameEventHandler::ApplyActivityIcon()
{
	if (PreferencesCache::EnableReforgedMainMenuInitial == PreferencesCache::EnableReforgedMainMenu) {
		return;
	}

	PreferencesCache::EnableReforgedMainMenuInitial = PreferencesCache::EnableReforgedMainMenu;

	// These calls will kill the app in a second, so it should be called only on exit
	if (PreferencesCache::EnableReforgedMainMenu) {
		LOGI("Changed activity icon to \"Reforged\"");
		Backends::AndroidJniWrap_Activity::SetActivityEnabled(".MainActivityReforged"_s, true);
		Backends::AndroidJniWrap_Activity::SetActivityEnabled(".MainActivityLegacy"_s, false);
	} else {
		LOGI("Changed activity icon to \"Legacy\"");
		Backends::AndroidJniWrap_Activity::SetActivityEnabled(".MainActivityLegacy"_s, true);
		Backends::AndroidJniWrap_Activity::SetActivityEnabled(".MainActivityReforged"_s, false);
	}
}
#endif

#if defined(WITH_MULTIPLAYER) && defined(WITH_THREADS) && !defined(DEATH_TARGET_EMSCRIPTEN)
void GameEventHandler::RunDedicatedServer(StringView configPath)
{
	if (PreferencesCache::FirstRun) {
		// Save the preferences immediately if the config file doesn't exist
		PreferencesCache::Save();
	}

	ServerInitialization serverInit;
	if (!configPath.empty()) {
		serverInit.Configuration = NetworkManager::LoadServerConfigurationFromFile(configPath);
	} else {
		serverInit.Configuration = NetworkManager::CreateDefaultServerConfiguration();
	}
	serverInit.InitialLevel.IsLocalSession = false;
	serverInit.InitialLevel.IsReforged = PreferencesCache::EnableReforgedGameplay;
	serverInit.Configuration.GameMode = MpGameMode::Cooperation;
	if (!serverInit.Configuration.Playlist.empty()) {
		if (serverInit.Configuration.PlaylistIndex < 0 || serverInit.Configuration.PlaylistIndex >= serverInit.Configuration.Playlist.size()) {
			serverInit.Configuration.PlaylistIndex = 0;
		}
		if (serverInit.Configuration.RandomizePlaylist) {
			Random().Shuffle<PlaylistEntry>(serverInit.Configuration.Playlist);
		}
	}

	WaitForVerify();
	if (!CreateServer(Death::move(serverInit))) {
		LOGE("Server cannot be started because of invalid configuration");
		theApplication().Quit();
		return;
	} 

	StartProcessingStdin();
}

StringView GameEventHandler::FindServerConfigPath(const AppConfiguration& config, std::int32_t from)
{
	// A path can start with a slash too, so only known switches are skipped
	static constexpr StringView Switches[] = { "/bypass-cache"_s, "/cheats"_s, "/cheats-lives"_s, "/cheats-unlock"_s, "/fullscreen"_s, "/log"_s, "/mute"_s,
		"/no-rescale"_s, "/no-rgb"_s, "/no-vsync"_s, "/reset-config"_s, "/reset-controls"_s, "/server"_s, "--server"_s, "/windowed"_s };

	for (std::int32_t i = from; i < config.GetArgc(); i++) {
		StringView arg = config.GetArgv(i);
		bool takesValue = (arg == "/config"_s || arg == "/gpu-workaround"_s);
		bool isSwitch = (takesValue || arg.hasPrefix("/log:"_s) || arg.hasPrefix("/max-fps:"_s) || arg.hasPrefix("/script-debug"_s) ||
			std::find(std::begin(Switches), std::end(Switches), arg) != std::end(Switches));
#	if defined(WITH_LEVEL_PACKS)
		isSwitch = (isSwitch || IsLevelPackSwitch(arg, takesValue));
#	endif
		if (!isSwitch) {
			return arg;
		}
		i += (takesValue ? 1 : 0);
	}
	return {};
}

/** @brief Reads a single line from standard input, returns `false` on end of input or an error */
static bool ReadLineFromStdin(String& line)
{
	static char buffer[4096];

#	if defined(DEATH_TARGET_WINDOWS)
	HANDLE hStdIn = ::GetStdHandle(STD_INPUT_HANDLE);
	DWORD consoleMode;
	if (::GetConsoleMode(hStdIn, &consoleMode)) {
		wchar_t bufferW[4096];
		DWORD charsRead;
		if (!::ReadConsoleW(hStdIn, bufferW, DWORD(arraySize(bufferW)), &charsRead, nullptr)) {
			return false;
		}
		line = Utf8::FromUtf16(arrayView(bufferW, charsRead));
		return true;
	}
#	endif

#	if defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX) || defined(DEATH_TARGET_WINDOWS)
	// Reading the descriptor directly instead of using `fgets()` on purpose --- a thread parked in stdio keeps
	// the lock of `stdin` held, and the stream cleanup that runs when the process exits then blocks on it, so
	// the server would never finish shutting down unless the input happened to be closed first
	static std::size_t bufferLength = 0;

	while (true) {
		if (char* newline = (char*)std::memchr(buffer, '\n', bufferLength)) {
			std::size_t lineLength = (std::size_t)(newline - buffer);
			line = String(buffer, lineLength);
			bufferLength -= lineLength + 1;
			std::memmove(buffer, newline + 1, bufferLength);
			return true;
		}

		if (bufferLength >= sizeof(buffer)) {
			// The line doesn't fit in the buffer, report what was read so far and continue with the rest
			line = String(buffer, bufferLength);
			bufferLength = 0;
			return true;
		}

#		if defined(DEATH_TARGET_WINDOWS)
		// Input from a pipe or a file
		DWORD bytesRead;
		if (!::ReadFile(hStdIn, buffer + bufferLength, DWORD(sizeof(buffer) - bufferLength), &bytesRead, nullptr)) {
			bytesRead = 0;
		}
#		else
		ssize_t bytesRead = ::read(STDIN_FILENO, buffer + bufferLength, sizeof(buffer) - bufferLength);
		if (bytesRead < 0 && errno == EINTR) {
			// Interrupted by a signal, e.g., by the handler that begins the shutdown
			continue;
		}
#		endif
		if (bytesRead <= 0) {
			// The last line doesn't have to end with a new line
			line = String(buffer, bufferLength);
			bufferLength = 0;
			return !line.empty();
		}
		bufferLength += (std::size_t)bytesRead;
	}
#	else
	if (::fgets(buffer, sizeof(buffer), stdin) == nullptr) {
		return false;
	}
	line = buffer;
	return true;
#	endif
}

void GameEventHandler::StartProcessingStdin()
{
	Thread thread([](void* arg) {
		auto _this = static_cast<GameEventHandler*>(arg);
		DEATH_ASSERT(_this != nullptr);

		while (true) {
			String buffer;
			if (!ReadLineFromStdin(buffer)) {
				LOGW("Failed to read from stdin");
				break;
			}

			StringView line = buffer;
			line = line.trimmed();

			if (!line.empty()) {
				if (line == "/exit"_s || line == "/quit"_s) {
					// The network manager is torn down by `OnShutdown()` on the main thread, which owns it - doing
					// it from here would race with every other use of it, exactly like the termination signal
					// handler leaves the shutdown itself to the frame loop
					theApplication().Quit();
					break;
				} else {
					// The command runs on the main thread, because it reaches deep into the level handler and the
					// network manager, neither of which is safe to touch from here - the line has to be copied,
					// because `buffer` is gone by the time the callback runs
					_this->InvokeAsync([_this, command = String{line}]() {
						if (auto levelHandler = runtime_cast<MpLevelHandler>(_this->_currentHandler)) {
							if (!levelHandler->ProcessCommand({}, command, AdminRights::All) && !command.hasPrefix('/')) {
								levelHandler->SendMessageToAll(command, true);
							}
						}
					});
				}
			}
		}
	}, this);
}
#endif

#if defined(WITH_ADMIN_PANEL)
void GameEventHandler::OpenAdministration()
{
	// Not in the middle of what the menu or the console that asked for it is doing
	InvokeAsync([this]() {
		if (CreateAdminPanel()) {
			_adminPanel->OpenWindow();
		}
	});
}

void GameEventHandler::ShowPlayerAdministration(std::uint32_t playerActorId, Vector2f pos)
{
	InvokeAsync([this, playerActorId, pos]() {
		if (CreateAdminPanel()) {
			_adminPanel->ShowPlayerMenu(playerActorId, pos);
		}
	});
}

bool GameEventHandler::CreateAdminPanel()
{
	if (_networkManager == nullptr || _networkManager->GetState() == NetworkState::Local ||
		!_networkManager->GetAdminClient()->CanOpenPage(AdminPage::Overview)) {
		return false;
	}
	if (_adminPanel == nullptr) {
		_adminPanel = std::make_unique<UI::Administration::AdminPanel>(*_networkManager);
		_adminPanel->OnStartSpectating = [this]() {
			auto levelHandler = runtime_cast<MpLevelHandler>(_currentHandler);
			if (levelHandler == nullptr || !levelHandler->IsSpectateAvailable()) {
				return false;
			}
			levelHandler->RequestSpectateMode(true);
			return true;
		};
		_adminPanel->OnWatchPlayer = [this](std::uint32_t playerActorId) {
			auto levelHandler = runtime_cast<MpLevelHandler>(_currentHandler);
			return (levelHandler != nullptr && levelHandler->WatchPlayer(playerActorId));
		};
	}
	return true;
}
#endif

#if defined(WITH_MULTIPLAYER)
void GameEventHandler::ConnectToServer(StringView endpoint, std::uint16_t defaultPort, StringView password, const Uuid* expectedServerId)
{
	LOGI("Preparing connection to \"{}\"...", endpoint);

	if (_networkManager != nullptr) {
		_networkManager->Dispose();
	}
	_networkManager = std::make_unique<NetworkManager>();
	if (expectedServerId != nullptr) {
		_networkManager->SetExpectedServerId(*expectedServerId);
	}
	// Only after the previous connection (and its network thread) is gone
	_serverRejected = false;
	_connectionId++;
	_offeredAssets.clear();
	_streamedAsset = nullptr;
	_streamedAssetRemaining = 0;
	_downloadedSize = 0;
	_networkManager->CreateClient(this, endpoint, defaultPort, 0xDEA00000 | (MultiplayerProtocolVersion & 0x000FFFFF));

	auto& serverConfig = _networkManager->GetServerConfiguration();
	serverConfig.ServerPassword = password;
}

bool GameEventHandler::CreateServer(ServerInitialization&& serverInit)
{
#	if defined(DEATH_TARGET_EMSCRIPTEN)
	// Creating a server is not supported on Emscripten
	return false;
#	else
	_networkManager = std::make_unique<NetworkManager>();
	_connectionId++;

	if (serverInit.Configuration.ServerName.empty()) {
		// TRANSLATORS: Default name of a multiplayer server created without a name, shown in the server list
		serverInit.Configuration.ServerName = _("Untitled server");
	}

	// Applies the first round of the playlist from the current one on whose level exists, the others are skipped as later
	auto applyPlaylist = [](ServerConfiguration& serverConfig, LevelInitialization& levelInit, std::int32_t offset) {
		std::int32_t count = std::int32_t(serverConfig.Playlist.size());
		if (serverConfig.PlaylistIndex < 0 || serverConfig.PlaylistIndex >= count) {
			return false;
		}
		for (std::int32_t i = offset; i < count; i++) {
			std::int32_t index = (serverConfig.PlaylistIndex + i) % count;
			PlaylistEntry playlistEntry = serverConfig.Playlist[index];
			String levelName = ContentResolver::Get().ResolveLevelName(playlistEntry.LevelName);
			if (!ContentResolver::Get().LevelExists(levelName)) {
				LOGW("Level \"{}\" of the playlist doesn't exist, skipping the round", playlistEntry.LevelName);
				continue;
			}
			serverConfig.PlaylistIndex = index;
			NetworkManager::ApplyPlaylistEntry(serverConfig, playlistEntry);
			serverConfig.GameMode = playlistEntry.GameMode;
			levelInit.LevelName = Death::move(levelName);
			levelInit.IsReforged = serverConfig.ReforgedGameplay;
			return true;
		}
		return false;
	};
	bool usesPlaylist = applyPlaylist(serverInit.Configuration, serverInit.InitialLevel, 0);

	if (serverInit.InitialLevel.LevelName.empty()) {
		LOGE("Initial level is not specified or doesn't exist");
		_networkManager = nullptr;
		return false;
	} else if (!ContentResolver::Get().LevelExists(serverInit.InitialLevel.LevelName)) {
		LOGE("Cannot find initial level \"{}\"", serverInit.InitialLevel.LevelName);
		_networkManager = nullptr;
		return false;
	}

	serverInit.InitialLevel.IsReforged = serverInit.Configuration.ReforgedGameplay;

	if (!_networkManager->CreateServer(this, Death::move(serverInit.Configuration))) {
		_networkManager = nullptr;
		return false;
	}

	auto& serverConfig = _networkManager->GetServerConfiguration();
	LOGI("Creating {} server \"{}\" on port {}...", serverConfig.IsPrivate ? "private"_s : "public"_s, serverConfig.ServerName, serverConfig.ServerPort);

	InvokeAsync([this, serverInit = Death::move(serverInit), applyPlaylist, usesPlaylist]() mutable {
		auto levelHandler = std::make_shared<MpLevelHandler>(this,
			_networkManager.get(), MpLevelHandler::LevelState::InitialUpdatePending);
		bool isLoaded = levelHandler->Initialize(serverInit.InitialLevel);
		std::int32_t triesLeft = (usesPlaylist ? std::int32_t(_networkManager->GetServerConfiguration().Playlist.size()) - 1 : 0);
		while (!isLoaded && triesLeft-- > 0 && applyPlaylist(_networkManager->GetServerConfiguration(), serverInit.InitialLevel, 1)) {
			LOGW("Trying the next round of the playlist with level \"{}\"", serverInit.InitialLevel.LevelName);
			levelHandler = std::make_shared<MpLevelHandler>(this, _networkManager.get(), MpLevelHandler::LevelState::InitialUpdatePending);
			isLoaded = levelHandler->Initialize(serverInit.InitialLevel);
		}
		if (!isLoaded) {
			if (QuitIfDedicatedServer(serverInit.InitialLevel.LevelName)) {
				return;
			}
			LOGE("Failed to load initial level \"{}\", disposing network manager", serverInit.InitialLevel.LevelName);
			levelHandler = nullptr;
			_networkManager->Dispose();
			_networkManager = nullptr;
			InGameConsole::Clear();
			auto mainMenu = std::make_shared<Menu::MainMenu>(this, false);
			mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot load specified level!\f[/c]\n\n\nMake sure all necessary files\nare accessible and try it again."), true);
			SetStateHandler(Death::move(mainMenu));
			return;
		}
		SetStateHandler(Death::move(levelHandler));
	});

	return true;
#	endif
}

AuthRequest GameEventHandler::CreateAuthRequest() const
{
	AuthRequest request;
	request.ServerPassword = _networkManager->GetServerConfiguration().ServerPassword;

	request.PlayerName = PreferencesCache::GetEffectivePlayerName();
	if (request.PlayerName.empty()) {
		request.PlayerName = "Unknown"_s;
	}
	if (request.PlayerName.size() > ConnectionHandshake::MaxPlayerNameLength) {
		auto [_, prevChar] = Utf8::PrevChar(request.PlayerName, ConnectionHandshake::MaxPlayerNameLength);
		request.PlayerName = request.PlayerName.prefix(prevChar);
	}

#	if defined(DEATH_TARGET_ANDROID)
	request.DeviceId = Backends::AndroidJniWrap_Secure::GetAndroidId();
#	endif
#	if (defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)) || defined(DEATH_TARGET_UNIX)
	if (PreferencesCache::EnableDiscordIntegration && UI::DiscordRpcClient::Get().IsSupported()) {
		request.UserId = UI::DiscordRpcClient::Get().GetUserId();
	}
#	endif

	// Player character recolor (so other peers see the correct colors)
	request.FurColor = PreferencesCache::PlayerFurColors[0];
	return request;
}

ConnectionResult GameEventHandler::OnPeerConnected(const Peer& peer, std::uint32_t clientData)
{
	LOGI("Peer connected ({}) [{}]", _networkManager->AddressToString(peer), peer);

	if (_networkManager->GetState() == NetworkState::Listening) {
		// The same for every server, the level editor hosts one too
		ConnectionResult result = _networkManager->AcceptServerPeer(peer, clientData);
		if (!result) {
			return result;
		}
	} else {
		// Who the player is goes only to a server that proved its own identity, see ServerPacketType::HelloResponse
		if (!_networkManager->SendHello(peer)) {
			_serverRejected = true;
			OnPeerDisconnected(peer, Reason::AuthFailed);
		}
	}

	return true;
}

void GameEventHandler::OnPeerDisconnected(const Peer& peer, Reason reason)
{
	if (auto peerDesc = _networkManager->GetPeerDescriptor(peer)) {
		LOGI("Peer disconnected \"{}\" ({}) [{}]: {} ({})", peerDesc->PlayerName.data(),
			_networkManager->AddressToString(peer), peer, NetworkManagerBase::ReasonToString(reason), reason);
	} else if (peer && _networkManager->GetState() == NetworkState::Listening) {
		// It was refused right after it connected, which is already in the log
		LOGD("Peer disconnected ({}) [{}]: {} ({})", _networkManager->AddressToString(peer), peer,
			NetworkManagerBase::ReasonToString(reason), reason);
	} else if (peer) {
		LOGI("Peer disconnected ({}) [{}]: {} ({})", _networkManager->AddressToString(peer), peer,
			NetworkManagerBase::ReasonToString(reason), reason);
	} else {
		LOGI("Peer disconnected [{}]: {} ({})", peer, NetworkManagerBase::ReasonToString(reason), reason);
	}

	if (auto multiLevelHandler = AcquireNetworkLevelHandler()) {
		if (multiLevelHandler->OnPeerDisconnected(peer, reason)) {
			return;
		}
	}

	if (_networkManager != nullptr && _networkManager->GetState() != NetworkState::Listening) {
		InvokeAsync([this, reason, connectionId = _connectionId.load()]() {
			if (connectionId != _connectionId) {
				// The player is already connecting somewhere else
				return;
			}
			// Only if it was found out here, a server could send the same reason too
			UnconfirmedServer unconfirmedServer;
			bool isUnconfirmed = (reason == Reason::ServerIdentityMismatch && _networkManager != nullptr && _networkManager->TryGetUnconfirmedServer(unconfirmedServer));
			if (_networkManager != nullptr) {
				_networkManager->Dispose();
				_networkManager = nullptr;
				_streamedAsset = nullptr;
			}
			InGameConsole::Clear();
			Menu::MainMenu* mainMenu;
			if (mainMenu = runtime_cast<Menu::MainMenu>(_currentHandler.get())) {
				if (!runtime_cast<Menu::SimpleMessageSection>(mainMenu->GetCurrentSection())) {
					mainMenu->Reset();
				}
			} else {
				auto newHandler = std::make_shared<Menu::MainMenu>(this, false);
				mainMenu = newHandler.get();
				SetStateHandler(Death::move(newHandler));
			}

			switch (reason) {
				case Reason::InvalidParameter: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nInvalid parameter specified."), true); break;
				case Reason::IncompatibleVersion: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nYour client version is not compatible with the server."), true); break;
				case Reason::ProtocolViolation: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Connection has been closed!\f[/c]\n\n\nThe client was rejected due to malformed communication protocol."), true); break;
				case Reason::SecurityPolicyViolation: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nThe connection was denied by the web browser.\nOne of the reasons may be connecting to an unsecured WebSocket."), true); break;
				case Reason::AuthFailed: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nAuthentication failed.\nContact server administrators for more information."), true); break;
				case Reason::InvalidPassword: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nInvalid password specified."), true); break;
				case Reason::InvalidPlayerName: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nInvalid player name specified.\nPlease check your profile and try it again."), true); break;
				case Reason::NotInWhitelist: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nThis client is not in the server whitelist.\nContact server administrators for more information."), true); break;
				case Reason::Requires3rdPartyAuthProvider: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nServer requires 3rd party authentication provider.\nContact server administrators for more information."), true); break;
				case Reason::ServerIsFull: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nServer capacity is full.\nPlease try it later."), true); break;
				case Reason::ServerNotReady: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nServer is not in a state where it can process your request.\nPlease try again in a few seconds."), true); break;
				case Reason::ServerStopped: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Connection has been closed!\f[/c]\n\n\nServer is shutting down.\nPlease try it later."), true); break;
				case Reason::ServerStoppedForMaintenance: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Connection has been closed!\f[/c]\n\n\nServer is shutting down for maintenance.\nPlease try it again later."), true); break;
				case Reason::ServerStoppedForReconfiguration: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Connection has been closed!\f[/c]\n\n\nServer is shutting down for reconfiguration.\nPlease try it again later."), true); break;
				case Reason::ServerStoppedForUpdate: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Connection has been closed!\f[/c]\n\n\nServer is shutting down for update.\nPlease check your client version and try it again in a minute."), true); break;
				case Reason::ConnectionLost: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Connection has been lost!\f[/c]\n\n\nPlease try it again and if the problem persists,\ncheck your network connection."), true); break;
				case Reason::ConnectionTimedOut: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nThe server is not responding for connection request."), true); break;
				case Reason::Kicked: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Connection has been closed!\f[/c]\n\n\nYou have been \f[c:#907050]kicked\f[/c] off the server.\nContact server administrators for more information."), true); break;
				case Reason::Banned: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Connection has been closed!\f[/c]\n\n\nYou have been \f[c:#725040]banned\f[/c] off the server.\nContact server administrators for more information."), true); break;
				case Reason::CheatingDetected: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Connection has been closed!\f[/c]\n\n\nCheating detected."), true); break;
				case Reason::AssetStreamingNotAllowed: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nYour client doesn't contain required assets.\nPlease download the required files and try it again."), true); break;
				case Reason::Idle: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Connection has been closed!\f[/c]\n\n\nThe server has disconnected you due to inactivity."), true); break;
				case Reason::ServerIdentityMismatch: {
					if (isUnconfirmed) {
						// TRANSLATORS: Question when a player connects to an address where another server was before
						mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Another server is at this address now!\f[/c]\n\n\nIt may have been installed again, or somebody may be pretending to be it.\nNothing was sent to it yet, not even the password."),
							// TRANSLATORS: Hint below the question, "Fire" and "Menu" are names of actions, keep the color tags as they are
							_("Press \f[c:#d0705d]Fire\f[/c] to connect anyway, or \f[c:#d0705d]Menu\f[/c] to go back"), [this, server = Death::move(unconfirmedServer)]() {
								InvokeAsync([this, server]() {
									KnownServers::SetIdentity(server.Endpoint, server.ServerId);
									SetStateHandler(std::make_shared<LoadingHandler>(this, true));
									ConnectToServer(server.Endpoint, server.DefaultPort, server.Password);
								});
							});
						break;
					}
					mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nThis is not the server you selected, somebody may be pretending to be it.\nPlease refresh the server list and try it again."), true);
					break;
				}
				case Reason::ScriptsNotAllowed: mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nThe level requires scripting, which is not allowed.\nPlease enable it in the options and try it again."), true); break;
			}
		});
	}
}

void GameEventHandler::RejectServer(const Peer& peer, StringView packetName)
{
	LOGE("Server sent malformed {} packet, disconnecting", packetName);
	if (_streamedAsset != nullptr) {
		_streamedAsset = nullptr;
		fs::RemoveFile(_streamedAssetPath);
	}
	_serverRejected = true;
	OnPeerDisconnected(peer, Reason::ProtocolViolation);
}

void GameEventHandler::OnPacketReceived(const Peer& peer, std::uint8_t channelId, std::uint8_t packetType, ArrayView<const std::uint8_t> data)
{
	// A server can be anyone's, so nothing it sends may cost the client all of its memory or storage
	constexpr std::uint32_t MaxAssetCount = 1024;
	constexpr std::uint32_t MaxAssetPathLength = 512;
	constexpr std::int64_t MaxAssetSize = 256 * 1024 * 1024;
	constexpr std::int64_t MaxDownloadedSize = 2048LL * 1024 * 1024;

	bool isServer = (_networkManager->GetState() == NetworkState::Listening);
	if (!isServer && _serverRejected) {
		return;
	}
	// Keeps the data of an encrypted packet once it's decrypted
	Array<std::uint8_t> buffer;
	if (isServer) {
		// A ping is answered and a peer authenticated the same for every server, the level editor hosts one too
		if (_networkManager->HandleServerPacket(peer, packetType, data, buffer)) {
			return;
		}
		if (packetType == (std::uint8_t)ClientPacketType::AdminRequest) {
			// It doesn't belong to a level, so it can't be lost while the next one is loading
			auto peerDesc = _networkManager->GetPeerDescriptor(peer);
			if DEATH_UNLIKELY(peerDesc == nullptr || !peerDesc->IsAuthenticated) {
				return;
			}
			// Everybody else can only ask for being one, all requests wait in memory until the level is loaded
			constexpr std::size_t MaxLoginSize = 256;
			if DEATH_UNLIKELY(data.size() > MaxLoginSize && !peerDesc->IsAdmin() && !peerDesc->IsUploading) {
				return;
			}
			Array<std::uint8_t> request{NoInit, data.size()};
			std::memcpy(request.data(), data.data(), data.size());
			InvokeAsync([this, peer, peerDesc = Death::move(peerDesc), request = Death::move(request)]() {
				// The peer can be gone by now, and its handle can already belong to somebody else
				if (_networkManager == nullptr || _networkManager->GetPeerDescriptor(peer) != peerDesc) {
					return;
				}
				if (auto* administration = _networkManager->GetAdministration()) {
					administration->HandleRequest(peer, request);
				}
			});
			return;
		}
	} else {
		if DEATH_UNLIKELY(!_networkManager->DecryptPacketFromServer(packetType, data, buffer)) {
			LOGW("[MP] Dropped a packet of the server that isn't properly encrypted ({})", packetType);
			return;
		}

		switch ((ServerPacketType)packetType) {
			case ServerPacketType::HelloResponse: {
				Reason reason = _networkManager->HandleHelloResponse(peer, data, CreateAuthRequest());
				if (reason != Reason::Unknown) {
					// Everything the server sends after this is for a session that won't happen, and the level load
					// it's about to request would otherwise race with the teardown below
					_serverRejected = true;
					OnPeerDisconnected(peer, reason);
				}
				return;
			}
			case ServerPacketType::AdminResponse: {
				// It can come at any time, also while there's no level
				Array<std::uint8_t> response{NoInit, data.size()};
				std::memcpy(response.data(), data.data(), data.size());
				InvokeAsync([this, response = Death::move(response), connectionId = _connectionId.load()]() {
					if (connectionId != _connectionId || _networkManager == nullptr) {
						return;
					}
					AdminLoginResult result;
					if (_networkManager->HandleAdminResponse(response, result)) {
						if (auto levelHandler = runtime_cast<MpLevelHandler>(_currentHandler)) {
							levelHandler->OnAdminStatusChanged(result);
						}
					}
				});
				return;
			}
			case ServerPacketType::ValidateAssets: {
				MemoryStream packet(data);
				std::uint32_t assetCount = packet.ReadVariableUint32();

				LOGD("[MP] ServerPacketType::ValidateAssets - {} assets", assetCount);
				if DEATH_UNLIKELY(assetCount > MaxAssetCount) {
					RejectServer(peer, "ValidateAssets"_s);
					return;
				}

				_offeredAssets.clear();
				MemoryStream packetOut(8 + assetCount * 64);
				packetOut.WriteVariableUint32(assetCount);
				String levelName;
				bool levelScriptOffered = false;
				for (std::uint32_t i = 0; i < assetCount; i++) {
					MpLevelHandler::AssetType type = (MpLevelHandler::AssetType)packet.ReadValue<std::uint8_t>();
					std::uint32_t pathLength = packet.ReadVariableUint32();
					if DEATH_UNLIKELY(pathLength > MaxAssetPathLength || packet.GetPosition() + pathLength > packet.GetSize()) {
						RejectServer(peer, "ValidateAssets"_s);
						return;
					}
					String path{NoInit, pathLength};
					packet.Read(path.data(), pathLength);
					_offeredAssets.emplace_back((std::uint8_t)type, path);

					packetOut.WriteValue<std::uint8_t>((std::uint8_t)type);
					packetOut.WriteVariableUint32((std::uint32_t)path.size());
					packetOut.Write(path.data(), (std::int64_t)path.size());

					String fullPath;
					if (type == MpLevelHandler::AssetType::Level) {
						levelName = path;
						fullPath = MpLevelHandler::GetAssetFullPath(type, path, _networkManager->GetServerConfiguration().UniqueServerID);
					} else if (type == MpLevelHandler::AssetType::Script) {
						// The level comes first, the files of its script are found as the script finds them
						levelScriptOffered |= (!levelName.empty() && path == String(levelName + ".j2as"_s));
						fullPath = MpLevelHandler::GetScriptAssetFullPath(levelName, path, _networkManager->GetServerConfiguration().UniqueServerID);
					} else {
						fullPath = MpLevelHandler::GetAssetFullPath(type, path, _networkManager->GetServerConfiguration().UniqueServerID);
					}
					if (!fullPath.empty()) {
						auto s = fs::Open(fullPath, FileAccess::Read);
						packetOut.WriteVariableInt64(s->GetSize());
						packetOut.WriteValueAsLE<std::uint32_t>(nCine::crc32(*s));
					} else {
						packetOut.WriteVariableInt64(0);
						packetOut.WriteValueAsLE<std::uint32_t>(0);
					}
				}

				// The server lets a client that doesn't run level scripts only spectate a level with a script
#if defined(WITH_ANGELSCRIPT)
				bool canRunScripts = PreferencesCache::AllowUnsignedScripts;
#else
				bool canRunScripts = false;
#endif
				packetOut.WriteValue<std::uint8_t>(canRunScripts ? 0x00 : 0x01);
				_networkManager->SetLevelScriptOffered(levelScriptOffered);

				_networkManager->SendTo(peer, NetworkChannel::Main, (std::uint8_t)ClientPacketType::ValidateAssetsResponse, packetOut);
				return;
			}
			case ServerPacketType::StreamAsset: {
				MemoryStream packet(data);
				std::uint8_t flags = packet.ReadValue<std::uint8_t>();

				switch (flags & 0x0f) {
					case 1: { // Begin
						MpLevelHandler::AssetType type = (MpLevelHandler::AssetType)packet.ReadValue<std::uint8_t>();
						std::uint32_t pathLength = packet.ReadVariableUint32();
						if DEATH_UNLIKELY(pathLength > MaxAssetPathLength || packet.GetPosition() + pathLength > packet.GetSize()) {
							RejectServer(peer, "StreamAsset"_s);
							return;
						}
						String path{NoInit, pathLength};
						packet.Read(path.data(), pathLength);
						std::int64_t size = packet.ReadVariableInt64();

						bool wasOffered = false;
						for (const auto& asset : _offeredAssets) {
							if (asset.first() == (std::uint8_t)type && asset.second() == path) {
								wasOffered = true;
								break;
							}
						}
						if DEATH_UNLIKELY(!wasOffered || size < 0 || size > MaxAssetSize || size > MaxDownloadedSize - _downloadedSize) {
							LOGE("Server wants to send asset \"{}\" with {} bytes, which wasn't offered or is too large", path, size);
							RejectServer(peer, "StreamAsset"_s);
							return;
						}
						_downloadedSize += size;
						_streamedAssetRemaining = size;

						StringView typeName;
						switch (type) {
							case MpLevelHandler::AssetType::Level: typeName = "Level"_s; break;
							case MpLevelHandler::AssetType::TileSet: typeName = "TileSet"_s; break;
							case MpLevelHandler::AssetType::Music: typeName = "Music"_s; break;
							case MpLevelHandler::AssetType::Script: typeName = "Script"_s; break;
							default: typeName = "Unknown"_s; break;
						}

						LOGI("Downloading asset \"{}\" ({}) with {} bytes", path, typeName, size);

						auto fullPath = MpLevelHandler::GetAssetFullPath(type, path, _networkManager->GetServerConfiguration().UniqueServerID, true);
						if (!fullPath.empty()) {
							fs::CreateDirectories(fs::GetDirectoryName(fullPath));
							_streamedAssetPath = fullPath;

							// The chunks arrive on the network thread, which services the connection only between them, so they're
							// collected into fewer, larger writes - a slow memory card stalls it far less often (see enet.h on the 3DS)
							_streamedAsset = fs::Open(fullPath, FileAccess::Write, 64 * 1024);
							if (_streamedAsset->IsValid()) {
								break;
							}
						}

						_streamedAsset = nullptr;
						LOGE("Failed to create asset \"{}\"", path);
						break;
					}
					case 2: { // Chunk
						if (_streamedAsset != nullptr && _streamedAsset->IsValid()) {
							std::int64_t size = packet.ReadVariableInt64();
							const std::uint8_t* ptr = (size > 0 && size <= _streamedAssetRemaining ? packet.GetCurrentPointer(size) : nullptr);
							if DEATH_UNLIKELY(ptr == nullptr) {
								RejectServer(peer, "StreamAsset"_s);
								return;
							}
							_streamedAsset->Write(ptr, size);
							_streamedAssetRemaining -= size;
						}
						break;
					}
					case 3: { // End
						if (_streamedAsset != nullptr) {
							_streamedAsset = nullptr;
							if DEATH_UNLIKELY(_streamedAssetRemaining > 0) {
								LOGE("Asset \"{}\" is incomplete, {} bytes are missing", _streamedAssetPath, _streamedAssetRemaining);
								fs::RemoveFile(_streamedAssetPath);
							}
						}
						break;
					}
					default: {
						LOGD("[MP] ServerPacketType::StreamAsset - Unsupported flags (0x{:.2x})", flags);
						break;
					}
				}
				return;
			}
			case ServerPacketType::LoadLevel: {
				MemoryStream packet(data);
				std::uint32_t flags = packet.ReadVariableUint32();
				MpLevelHandler::LevelState levelState = (MpLevelHandler::LevelState)packet.ReadValue<std::uint8_t>();
				MpGameMode gameMode = (MpGameMode)packet.ReadValue<std::uint8_t>();
				ExitType lastExitType = (ExitType)packet.ReadValue<std::uint8_t>();
				std::uint32_t levelNameLength = packet.ReadVariableUint32();
				if DEATH_UNLIKELY(levelNameLength > MaxAssetPathLength || packet.GetPosition() + levelNameLength > packet.GetSize()) {
					RejectServer(peer, "LoadLevel"_s);
					return;
				}
				String levelName{NoInit, levelNameLength};
				packet.Read(levelName.data(), levelNameLength);
				if DEATH_UNLIKELY(!Formats::LevelFile::IsSafeTileSetPath(levelName)) {
					RejectServer(peer, "LoadLevel"_s);
					return;
				}
				std::int32_t initialPlayerHealth = packet.ReadVariableInt32();
				std::uint32_t maxGameTimeSecs = packet.ReadVariableUint32();
				std::uint32_t totalKills = packet.ReadVariableUint32();
				std::uint32_t totalLaps = packet.ReadVariableUint32();
				std::uint32_t totalTreasureCollected = packet.ReadVariableUint32();
				std::uint8_t allowedPlayerTypes = packet.ReadValue<std::uint8_t>();
				std::uint32_t levelNumber = packet.ReadVariableUint32();
				SmallVector<String, 0> mutators;
				std::uint32_t mutatorCount = (packet.GetPosition() < packet.GetSize() ? packet.ReadVariableUint32() : 0);
				if DEATH_UNLIKELY(mutatorCount > MutatorCatalog::MaxCount) {
					RejectServer(peer, "LoadLevel"_s);
					return;
				}
				for (std::uint32_t i = 0; i < mutatorCount; i++) {
					std::uint32_t nameLength = packet.ReadVariableUint32();
					if DEATH_UNLIKELY(nameLength > MaxAssetPathLength || packet.GetPosition() + nameLength > packet.GetSize()) {
						RejectServer(peer, "LoadLevel"_s);
						return;
					}
					String name{NoInit, nameLength};
					packet.Read(name.data(), nameLength);
					if DEATH_UNLIKELY(!name.empty() && (MutatorCatalog::NormalizeName(name) != name || name.contains('/'))) {
						RejectServer(peer, "LoadLevel"_s);
						return;
					}
					mutators.push_back(Death::move(name));
				}

				LOGI("Server requested to load level \"{}\" - flags: 0x{:.2x}, gameMode: {}", levelName, flags, gameMode);

				InvokeAsync([this, connectionId = _connectionId.load(), flags, levelState, gameMode, lastExitType, levelName = Death::move(levelName), initialPlayerHealth, maxGameTimeSecs, totalKills, totalLaps, totalTreasureCollected, allowedPlayerTypes, levelNumber, mutators = Death::move(mutators)]() {
					if (_networkManager == nullptr || connectionId != _connectionId) {
						// The player has left in the meantime
						return;
					}

					bool isReforged = (flags & 0x01) != 0;
					bool enableLedgeClimb = (flags & 0x02) != 0;
					bool elimination = (flags & 0x04) != 0;
					bool enableSpectate = (flags & 0x08) != 0;
					bool playerStacking = (flags & 0x10) != 0;
					bool allowExtendedView = (flags & 0x20) != 0;

					LevelInitialization levelInit(levelName, GameDifficulty::Normal, isReforged);
					levelInit.IsLocalSession = false;
					levelInit.LastExitType = lastExitType;

					auto& serverConfig = _networkManager->GetServerConfiguration();
					serverConfig.GameMode = gameMode;
					serverConfig.ReforgedGameplay = isReforged;
					serverConfig.AllowLedgeClimb = enableLedgeClimb;
					serverConfig.Elimination = elimination;
					serverConfig.EnableSpectate = enableSpectate;
					serverConfig.AllowedPlayerTypes = allowedPlayerTypes;
					serverConfig.PlayerStacking = playerStacking;
					serverConfig.PlayerStackingSet = true;
					serverConfig.AllowExtendedView = allowExtendedView;
					serverConfig.AllowExtendedViewSet = true;
					serverConfig.InitialPlayerHealth = initialPlayerHealth;
					serverConfig.MaxGameTimeSecs = maxGameTimeSecs;
					serverConfig.TotalKills = totalKills;
					serverConfig.TotalLaps = totalLaps;
					serverConfig.TotalTreasureCollected = totalTreasureCollected;
					serverConfig.Mutators = mutators;

					ReleasePreviousHandler();

					auto levelHandler = std::make_shared<MpLevelHandler>(this,
						_networkManager.get(), levelState);
					levelHandler->SetLevelNumber(levelNumber);
					if (levelHandler->Initialize(levelInit)) {
						SetStateHandler(Death::move(levelHandler));
						return;
					}

					// Level failed to initialize
					if (_networkManager != nullptr) {
						_networkManager->Dispose();
						_networkManager = nullptr;
					}

					Menu::MainMenu* mainMenu;
					if (mainMenu = runtime_cast<Menu::MainMenu>(_currentHandler.get())) {
						if (!runtime_cast<Menu::SimpleMessageSection>(mainMenu->GetCurrentSection())) {
							mainMenu->Reset();
						}
					} else {
						auto newHandler = std::make_unique<Menu::MainMenu>(this, false);
						mainMenu = newHandler.get();
						SetStateHandler(Death::move(newHandler));
					}

					mainMenu->SwitchToSection<Menu::SimpleMessageSection>(_f("\f[c:#704a4a]Cannot connect to the server!\f[/c]\n\n\nYour client doesn't contain level \"{}\".\nPlease download the required files and try it again.", levelInit.LevelName), true);
				});
				break;
			}
		}
	}

	// Without a level handler (a level is loading), the packet is of no use for the next one, only an authentication matters
	// then - it's already remembered in the descriptor of the peer, and the next handler starts with these peers
	if (auto multiLevelHandler = AcquireNetworkLevelHandler()) {
		multiLevelHandler->OnPacketReceived(peer, channelId, packetType, data);
	}
}
#endif

void GameEventHandler::OnBeginInitialize()
{
#if defined(WITH_IMGUI)
	theApplication().GetDebugOverlaySettings().ShowInterface = true;
#endif

	_flags |= Flags::IsInitialized;

#if defined(WITH_AUDIO)
	// The audio device came up at its platform default; the user's mixing rate (if any) has to be in place
	// before the first music stream is opened, as the module decoders render at the device's rate
	if (PreferencesCache::AudioSampleRate > 0) {
		theServiceLocator().GetAudioDevice().SetMixingFrequency(PreferencesCache::AudioSampleRate);
	}
#endif
	// Likewise before the first handler lays its viewport out (a no-op everywhere but on PS Vita)
	PreferencesCache::ApplyRenderingResolution();
	PreferencesCache::ApplyPerformanceMetrics();

	auto& resolver = ContentResolver::Get();

#if defined(DEATH_TARGET_IOS)
	// Like Android below: once the app leaves the foreground (SDL reports it as the window losing focus) nothing
	// may touch the GPU any more - iOS terminates an app that renders in the background - so the whole loop
	// suspends until it is back, which also saves the game state on the way out (see OnSuspend)
	theApplication().SetAutoSuspension(true);
#endif

#if defined(DEATH_TARGET_WIIU)
	// The HOME menu appears only once the game has released the foreground, which a game that keeps stepping in the
	// background never does. Suspended, the loop only waits for SDL events, and wiiu-sdl2 waits for ProcUI's next
	// message inside that, until the game is back in the foreground or asked to exit
	theApplication().SetAutoSuspension(true);
#endif

#if defined(DEATH_TARGET_ANDROID)
	theApplication().SetAutoSuspension(true);

	if (Backends::AndroidJniWrap_Activity::HasExternalStoragePermission()) {
		_flags |= Flags::HasExternalStoragePermission;
	}

	// Try to load gamepad mappings from parent directory of `Source` on Android
	String mappingsPath = fs::CombinePath(fs::GetDirectoryName(resolver.GetSourcePath()), "gamecontrollerdb.txt"_s);
	if (fs::IsReadableFile(mappingsPath)) {
		theApplication().GetInputManager().AddJoyMappingsFromFile(mappingsPath);
	}
#elif !defined(DEATH_TARGET_EMSCRIPTEN) && !defined(DEATH_TARGET_SWITCH) && !defined(DEATH_TARGET_WINDOWS_RT)
	// Try to load gamepad mappings from `Content` directory
	String mappingsPath = fs::CombinePath(resolver.GetContentPath(), "gamecontrollerdb.txt"_s);
	if (fs::IsReadableFile(mappingsPath)) {
		theApplication().GetInputManager().AddJoyMappingsFromFile(mappingsPath);
	}
	// Loaded after the shipped ones, so the user's mappings replace them
	StringView userContentPath = resolver.GetUserContentPath();
	if (!userContentPath.empty()) {
		String userMappingsPath = fs::CombinePath(userContentPath, "gamecontrollerdb.txt"_s);
		if (fs::IsReadableFile(userMappingsPath)) {
			theApplication().GetInputManager().AddJoyMappingsFromFile(userMappingsPath);
		}
	}
#endif

#if !defined(DEATH_TARGET_EMSCRIPTEN) && !defined(DEATH_TARGET_SWITCH) && !defined(DEATH_TARGET_WINDOWS_RT)
	// Try to load gamepad mappings also from config directory
	auto configDir = PreferencesCache::GetDirectory();
	if (!configDir.empty()) {
		String mappingsPath2 = fs::CombinePath(configDir, "gamecontrollerdb.txt"_s);
		if (fs::IsReadableFile(mappingsPath2)) {
			theApplication().GetInputManager().AddJoyMappingsFromFile(mappingsPath2);
		}
	}
#endif

#if defined(NCINE_HAS_WINDOWS)
#	if defined(DEATH_TARGET_WINDOWS_RT)
	// Xbox is always fullscreen
	if (PreferencesCache::EnableFullscreen || Environment::CurrentDeviceType == DeviceType::Xbox) {
#	else
	if (PreferencesCache::EnableFullscreen) {
#	endif
		theApplication().GetGfxDevice().SetResolution(true);
	}
	ApplyCursorPolicy();
#endif

	resolver.CompileShaders();
}

void GameEventHandler::OnAfterInitialize()
{
#if (defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)) || defined(DEATH_TARGET_UNIX)
	if (PreferencesCache::EnableDiscordIntegration) {
		DiscordRpcClient::Get().Connect("591586859960762378"_s);
	}
#endif

	if (PreferencesCache::Language[0] != '\0') {
		auto& resolver = ContentResolver::Get();
		auto& i18n = I18n::Get();
		StringView userContentPath = resolver.GetUserContentPath();
		// Custom translations are read, not mapped, so translators can overwrite them while the game runs
		if ((userContentPath.empty() || !i18n.LoadFromFile(fs::CombinePath({ userContentPath, "Translations"_s, String(PreferencesCache::Language + ".mo"_s) }), I18n::LoadMode::ReadIntoMemory)) &&
			!i18n.LoadFromFile(fs::CombinePath({ resolver.GetCachePath(), "Translations"_s, String(PreferencesCache::Language + ".mo"_s) }))) {
			i18n.LoadFromFile(fs::CombinePath({ resolver.GetContentPath(), "Translations"_s, String(PreferencesCache::Language + ".mo"_s) }));
		}
	}

#if defined(NCINE_HAS_WRITABLE_CACHE)
	RefreshCache();
#else
	// These platforms cannot write a cache at all, so their "Content" directory is always prebaked and
	// there is nothing to verify
	_flags |= Flags::IsVerified | Flags::IsPlayable;
#endif
}

void GameEventHandler::ReleasePreviousHandler()
{
	// Releases the outgoing handler, and everything it was the last owner of, BEFORE the incoming one starts
	// loading. The resource cache is mark-and-sweep - BeginLoading() only clears the Referenced flags and
	// EndLoading() frees what stayed unmarked - so both sets would otherwise be resident for the whole load.
	// That peak is what the consoles with little main memory cannot fit. The handler is destroyed first
	// because the sweep must not run while it is still using its resources, and the viewport chain has to let
	// go of its viewports before that.
	//
	// Every place that builds a new handler while the previous one is still alive has to call this: a level
	// being loaded (SetLevelHandler), a level change (ChangeLevel) and returning to the menu (GoToMainMenu)
	// all hit the same peak.
	if (_currentHandler == nullptr) {
		return;
	}
	_currentHandler->OnReplacing();
	if (!ReleaseAssetsBeforeLoading) {
		return;
	}

	Viewport::GetChain().clear();
	RememberSceneView();
	_currentHandler = nullptr;
#if defined(WITH_MULTIPLAYER)
	RefreshNetworkLevelHandler();
#endif

	auto& resolver = ContentResolver::Get();
	resolver.BeginLoading();
	resolver.EndLoading();
}

void GameEventHandler::RememberSceneView()
{
	// The next level eases its view from it, see IRootController::GetLastSceneView()
	_lastSceneView.Height = _currentHandler->GetSceneViewSize().Y;
	_lastSceneView.Bound = _currentHandler->GetSceneViewBound();
}

void GameEventHandler::SetStateHandler(std::shared_ptr<IStateHandler>&& handler)
{
	if (_currentHandler != nullptr) {
		RememberSceneView();
	}
	_currentHandler = Death::move(handler);

	Viewport::GetChain().clear();
	Vector2i res = theApplication().GetResolution();
	_currentHandler->OnInitializeViewport(res.X, res.Y);
#if defined(WITH_ADMIN_PANEL)
	if (_adminPanel != nullptr) {
		_adminPanel->OnInitializeViewport();
	}
#endif
	ApplyCursorPolicy();

#if defined(WITH_MULTIPLAYER)
	// Published only once the handler is fully initialized, because the network thread can pick it up immediately
	RefreshNetworkLevelHandler();

	if (_networkManager != nullptr) {
		_networkManager->SetStatusProvider(runtime_cast<IServerStatusProvider>(_currentHandler));
	}
#endif
}

#if defined(WITH_MULTIPLAYER)
void GameEventHandler::RefreshNetworkLevelHandler()
{
	auto nextHandler = runtime_cast<MpLevelHandler>(_currentHandler);

	// A thread that already took a copy keeps the outgoing handler alive by itself, but the reference dropped
	// here can still be the last one - `previousHandler` carries it out of the critical section, so the handler
	// is never destroyed under the lock
	std::shared_ptr<MpLevelHandler> previousHandler;
	{
#	if defined(WITH_THREADS)
		std::unique_lock<std::mutex> lock(_networkLevelHandlerLock);
#	endif
		previousHandler = Death::move(_networkLevelHandler);
		_networkLevelHandler = nextHandler;
	}

#	if defined(WITH_THREADS)
	// It has to be destroyed on this thread, so whatever another thread still does with it is waited for, it's never long
	for (std::int32_t i = 0; i < 200 && previousHandler != nullptr && previousHandler != nextHandler && previousHandler.use_count() > 1; i++) {
		Thread::Sleep(1);
	}
#	endif
}

std::shared_ptr<MpLevelHandler> GameEventHandler::AcquireNetworkLevelHandler()
{
#	if defined(WITH_THREADS)
	std::unique_lock<std::mutex> lock(_networkLevelHandlerLock);
#	endif
	return _networkLevelHandler;
}
#endif

void GameEventHandler::WaitForVerify()
{
	if ((_flags & Flags::IsVerified) != Flags::IsVerified) {
		LOGI("Waiting for content verification...");

		while ((_flags & Flags::IsVerified) != Flags::IsVerified) {
			Thread::Sleep(33);
		}
	}
}

#if defined(NCINE_HAS_WRITABLE_CACHE)
void GameEventHandler::RefreshCache()
{
	ZoneScopedC(0x888888);

	if (PreferencesCache::BypassCache) {
		LOGI("Cache is bypassed by command-line parameter");
		_flags |= Flags::IsVerified | Flags::IsPlayable;
		return;
	}

	// Kept alive for the whole conversion, every reporter handed out below only points at it
	Function<void(float)> reportProgress = [this](float value) {
		_initializationProgress.store((std::int32_t)(value * 1000.0f), std::memory_order_relaxed);
	};
	Compatibility::ConversionProgress progress(&reportProgress);

	auto& resolver = ContentResolver::Get();
	if (resolver.IsContentPrebaked()) {
		// The content tree already holds everything the conversion would produce, so there is nothing to
		// convert - and no original game files to ask for, they are not deployed with such a tree
		_flags |= Flags::IsVerified | Flags::IsPlayable;
		return;
	}

	constexpr std::uint64_t currentVersion = parseVersion(NCINE_VERSION_s);

	auto cachePath = fs::CombinePath(resolver.GetCachePath(), "Source.idx"_s);

	// Check cache state
	{
		auto s = fs::Open(cachePath, FileAccess::Read);
		if (s->GetSize() < 16) {
			LOGI("Cache not found, recreating it");
			goto RecreateCache;
		}

		std::uint64_t signature = s->ReadValueAsLE<std::uint64_t>();
		std::uint8_t fileType = s->ReadValue<std::uint8_t>();
		std::uint16_t version = s->ReadValueAsLE<std::uint16_t>();
		if (signature != 0x2095A59FF0BFBBEF || fileType != ContentFileType::CacheIndex || version != Compatibility::JJ2Anims::CacheVersion) {
			if (version > 0) {
				LOGI("Cache is outdated, recreating it (version changed from {} to {})", version, Compatibility::JJ2Anims::CacheVersion);
			} else {
				LOGI("Cache is outdated, recreating it (signature or version mismatch)");
			}
			goto RecreateCache;
		}

		std::uint8_t flags = s->ReadValue<std::uint8_t>();
		if ((flags & 0x01) == 0x01) {
			// Don't overwrite cache
			LOGI("Cache is protected");
			_flags |= Flags::IsVerified | Flags::IsPlayable;
			return;
		}

		String animsPath = fs::FindPathCaseInsensitive(fs::CombinePath(resolver.GetSourcePath(), "Anims.j2a"_s));
		if (!fs::IsReadableFile(animsPath)) {
			animsPath = fs::FindPathCaseInsensitive(fs::CombinePath(resolver.GetSourcePath(), "AnimsSw.j2a"_s));
		}
		std::int64_t animsCached = s->ReadValueAsLE<std::int64_t>();
		// The original files aren't needed anymore if everything is converted
		DateTime animsDate = fs::GetLastModificationTime(animsPath);
		std::int64_t animsModified = (animsDate.IsValid() ? animsDate.ToUnixMilliseconds() : animsCached);
		if (animsModified != 0 && animsCached != animsModified) {
			LOGI("Cache is outdated, recreating it (animations file modified)");
			goto RecreateCache;
		}

		// If some events were added, recreate cache
		std::uint16_t eventTypeCount = s->ReadValueAsLE<std::uint16_t>();
		if (eventTypeCount != (std::uint16_t)EventType::Count) {
			LOGI("Cache is outdated, recreating it (event type count changed from {} to {})", eventTypeCount, (std::uint16_t)EventType::Count);
			goto RecreateCache;
		}

		// Cache is up-to-date
		std::uint64_t lastVersion = s->ReadValueAsLE<std::uint64_t>();

		// Close the file, so it can be writable for possible update
		s = nullptr;

		// Only the levels that aren't converted yet are left to do here, so they get the whole range
		RefreshCacheLevels(false, progress);

		if (currentVersion != lastVersion) {
			if ((lastVersion & 0xFFFFFFFFULL) == 0x0FFFFFFFULL) {
				LOGI("Cache is already up-to-date, but created in experimental build v{}.{}.0", (lastVersion >> 48) & 0xFFFFULL, (lastVersion >> 32) & 0xFFFFULL);
			} else {
				LOGI("Cache is already up-to-date, but created in different build v{}.{}.{}", (lastVersion >> 48) & 0xFFFFULL, (lastVersion >> 32) & 0xFFFFULL, lastVersion & 0xFFFFFFFFULL);
			}

			WriteCacheDescriptor(cachePath, currentVersion, animsModified);

			if (!resolver.IsHeadless()) {
				std::uint32_t filesRemoved = RenderResources::GetBinaryShaderCache().Prune();
				LOGI("Pruning binary shader cache (removed {} directories)...", filesRemoved);
			}
		} else {
			LOGI("Cache is already up-to-date");
		}

		_flags |= Flags::IsVerified | Flags::IsPlayable;
		return;
	}

RecreateCache:
	// "Source" directory must be case in-sensitive
	String animsPath = fs::FindPathCaseInsensitive(fs::CombinePath(resolver.GetSourcePath(), "Anims.j2a"_s));
	if (!fs::IsReadableFile(animsPath)) {
		animsPath = fs::FindPathCaseInsensitive(fs::CombinePath(resolver.GetSourcePath(), "AnimsSw.j2a"_s));
		if (!fs::IsReadableFile(animsPath)) {
			String sourcePath = fs::GetAbsolutePath(resolver.GetSourcePath());
			if (sourcePath.empty()) {
				// If `Source` directory doesn't exist, GetAbsolutePath() will fail
				sourcePath = fs::CombinePath(fs::GetWorkingDirectory(), resolver.GetSourcePath());
			}

			LOGE("Cannot open \"…{}Source{}Anims.j2a\" file! Make sure Jazz Jackrabbit 2 files are present in \"{}\" directory.", fs::PathSeparator, fs::PathSeparator, sourcePath);
			_flags |= Flags::IsVerified;
			return;
		}
	}

	fs::CreateDirectories(resolver.GetCachePath());

	// Delete cache from previous versions
	String animationsPath = fs::CombinePath(resolver.GetCachePath(), "Animations"_s);
	fs::RemoveDirectoryRecursive(animationsPath);
	fs::RemoveDirectoryRecursive(fs::CombinePath(resolver.GetCachePath(), "Downloads"_s));

	// The outdated "Source.pak" is still mounted, and its open file would make writing the new one fail
	resolver.UnmountCachePaks();

	// Create .pak file, retrying a few times in case it is still held by something
	{
		Compatibility::JJ2Version version;
		Compatibility::AssetConverter::Result result = Compatibility::AssetConverter::Result::CannotWriteTarget;
		for (std::int32_t t = 1; t <= 5 && result == Compatibility::AssetConverter::Result::CannotWriteTarget; t++) {
			if (t > 1) {
				Thread::Sleep(t * 100);
			}
			result = Compatibility::AssetConverter::ConvertSourceAssets(animsPath, resolver.GetSourcePath(), resolver.GetCachePath(),
				version, Compatibility::AssetConverter::SourcePackage, progress.Narrow(0.0f, 0.25f));
		}

		if (result == Compatibility::AssetConverter::Result::CannotWriteTarget) {
			LOGE("Cannot open \"…{}Cache{}Source.pak\" file for writing! Please check if this file is accessible and try again.", fs::PathSeparator, fs::PathSeparator);
			resolver.RemountPaks();
			_flags |= Flags::IsVerified;
			return;
		} else if (result == Compatibility::AssetConverter::Result::IncompleteTarget) {
			LOGE("Cannot write \"…{}Cache{}Source.pak\" file! Please check if there is enough free space and try again.", fs::PathSeparator, fs::PathSeparator);
			resolver.RemountPaks();
			_flags |= Flags::IsVerified;
			return;
		} else if (result == Compatibility::AssetConverter::Result::UnsupportedVersion) {
			LOGE("Provided Jazz Jackrabbit 2 version is not supported. Make sure supported Jazz Jackrabbit 2 version is present in \"{}\" directory.", resolver.GetSourcePath());
			resolver.RemountPaks();
			_flags |= Flags::IsVerified;
			return;
		}
	}

	// A source directory that has collected levels from everywhere has far more of them than the original game
	// came with, so the levels get most of the range and the sprites and sounds only its beginning
	RefreshCacheLevels(true, progress.Narrow(0.25f, 1.0f));

	LOGI("Cache was recreated");
	std::int64_t animsModified = fs::GetLastModificationTime(animsPath).ToUnixMilliseconds();
	WriteCacheDescriptor(cachePath, currentVersion, animsModified);

	if (!resolver.IsHeadless()) {
		std::uint32_t filesRemoved = RenderResources::GetBinaryShaderCache().Prune();
		LOGI("Pruning binary shader cache (removed {} directories)...", filesRemoved);
	}

	resolver.RemountPaks();

	_flags |= Flags::IsVerified | Flags::IsPlayable;
}

void GameEventHandler::RefreshCacheLevels(bool recreateAll, Compatibility::ConversionProgress progress)
{
	ZoneScopedC(0x888888);

	auto& resolver = ContentResolver::Get();
#if defined(WITH_LEVEL_PACKS)
	Compatibility::AssetConverter::ConvertLevels(resolver.GetSourcePath(), resolver.GetCachePath(), recreateAll, progress.Narrow(0.0f, 0.9f));

	// Installed level packs are converted again by a new version of the converter
	auto& levelPacks = LevelPacks::LevelPackLibrary::Get();
	levelPacks.CleanUp();
	levelPacks.ReconvertStale(progress.Narrow(0.9f, 1.0f));
#else
	Compatibility::AssetConverter::ConvertLevels(resolver.GetSourcePath(), resolver.GetCachePath(), recreateAll, progress);
#endif
}
#endif

#if defined(WITH_UPDATE_CHECK)
void GameEventHandler::CheckUpdates()
{
#	if !defined(DEATH_DEBUG)
	ZoneScopedC(0x888888);

#	if defined(DEATH_TARGET_PSP)
	// Nothing on this console has joined an access point yet, and the wait for one belongs on a thread that
	// is not the main one - which this is, the whole check runs on the parallel initialization thread. The
	// association lasts no longer than this one request: unless the player goes looking for a game, the
	// update check is all a session does with the network, and the radio has no reason to stay up for it.
	Backends::PspNetwork::ScopedConnection connection;
#	endif

	String url = "https://de4th.dev/downloads/games/jazz2/updates?v=" NCINE_VERSION "&d=" + PreferencesCache::GetDeviceID();
	if (auto session = WebSession::GetDefault()) {
		auto request = session.CreateRequest(url);
		ApplyPlatformWebRequestOptions(request);
		auto result = request.Execute();
		if (result) {
			auto s = request.GetResponse().AsString();
			constexpr std::uint64_t currentVersion = parseVersion(NCINE_VERSION_s);
			std::uint64_t latestVersion = parseVersion(s);
			if (currentVersion < latestVersion) {
				_newestVersion = s;
			}
			return;
		}
		LOGW("Failed to check for updates: {}", result.error);
	}
#	endif
}
#endif

bool GameEventHandler::SetLevelHandler(const LevelInitialization& levelInit)
{
#if defined(WITH_MULTIPLAYER)
	if (!levelInit.IsLocalSession) {
		if (_networkManager == nullptr) {
			// Only a session that is connected or hosted goes on with another level of it
			LOGE("Level \"{}\" cannot be continued in multiplayer without a session", levelInit.LevelName);
			return false;
		}
		// TODO: Set proper game mode
		auto levelHandler = std::make_shared<MpLevelHandler>(this,
			_networkManager.get(), MpLevelHandler::LevelState::InitialUpdatePending);
		if (!levelHandler->Initialize(levelInit)) {
			return false;
		}
		SetStateHandler(Death::move(levelHandler));
		return true;
	} else if ((MpGameMode)levelInit.LocalMultiplayerGameMode != MpGameMode::Unknown) {
		// Local splitscreen multiplayer: create a socket-less local server running the chosen game mode, so all the
		// shared (server-authoritative) game-mode logic drives the match for the local splitscreen players
		auto serverConfig = NetworkManager::CreateDefaultServerConfiguration();
		serverConfig.GameMode = (MpGameMode)levelInit.LocalMultiplayerGameMode;
		serverConfig.ReforgedGameplay = levelInit.IsReforged;
		serverConfig.MinPlayerCount = 1;
		serverConfig.PreGameSecs = 0;	// Start the round immediately, no waiting for remote players
		// The playlist is the one of the server
		serverConfig.Playlist.clear();
		serverConfig.PlaylistIndex = -1;
		// There is no server to restrict anything in a local session, so the local preference decides alone
		serverConfig.AllowLedgeClimb = PreferencesCache::EnableLedgeClimb;

		_networkManager = std::make_unique<NetworkManager>();
		_networkManager->CreateLocalServer(this, Death::move(serverConfig));

		auto levelHandler = std::make_shared<MpLevelHandler>(this,
			_networkManager.get(), MpLevelHandler::LevelState::InitialUpdatePending);
		if (!levelHandler->Initialize(levelInit)) {
			return false;
		}
		SetStateHandler(Death::move(levelHandler));

#if !defined(SHAREWARE_DEMO_ONLY)
		// Starting a fresh local game invalidates any previous resumable state; a cooperative session saves its own
		// on exit, while competitive modes intentionally leave none
		RemoveResumableStateIfAny();
#endif
		return true;
	}

	// A leftover local multiplayer network manager (from a previous local splitscreen match) is no longer needed
	if (_networkManager != nullptr && _networkManager->GetState() == NetworkState::Local) {
		_networkManager->Dispose();
		_networkManager = nullptr;
	}
#endif

	ReleasePreviousHandler();

	auto levelHandler = std::make_shared<LevelHandler>(this);
	if (!levelHandler->Initialize(levelInit)) {
		return false;
	}
	SetStateHandler(Death::move(levelHandler));

#if !defined(SHAREWARE_DEMO_ONLY)
	if (levelInit.IsLocalSession) {
		RemoveResumableStateIfAny();
	}
#endif

	return true;
}

#if defined(WITH_MULTIPLAYER)
bool GameEventHandler::ReturnToPreviousLevel(LevelInitialization& levelInit, StringView previousLevelName)
{
	// A damaged level would end the whole server otherwise, although the level before it works
	if (_networkManager == nullptr || _networkManager->GetState() != NetworkState::Listening || previousLevelName.empty() || previousLevelName == levelInit.LevelName) {
		return false;
	}

	LOGE("Failed to load level \"{}\", going back to \"{}\"", levelInit.LevelName, previousLevelName);
	levelInit.LevelName = previousLevelName;
	return SetLevelHandler(levelInit);
}

bool GameEventHandler::QuitIfDedicatedServer(StringView levelName)
{
	// A dedicated server has nobody to show the main menu to, and the menu cannot be relied on to even load there:
	// a level that failed because the process ran out of file descriptors takes the menu's own resources down with
	// it, and the half-constructed menu crashed the server. It ends the same way as a failed initial level does in
	// CreateServer() instead - `OnShutdown()` still disposes the network manager, which delists the server and
	// notifies the webhook if there are any descriptors left to do it with.
	if (!ContentResolver::Get().IsHeadless()) {
		return false;
	}

	LOGE("Failed to load level \"{}\", shutting down server", levelName);
	theApplication().Quit();
	return true;
}
#endif

void GameEventHandler::HandleEndOfGame(const LevelInitialization& levelInit, bool playerDied)
{
	const PlayerCarryOver* firstPlayer;
	std::size_t playerCount = levelInit.GetPlayerCount(&firstPlayer);

	InGameConsole::Clear();
	auto mainMenu = std::make_shared<Menu::MainMenu>(this, false);
	if (playerCount == 1 && levelInit.IsLocalSession) {
		std::int32_t seriesIndex = Menu::HighscoresSection::TryGetSeriesIndex(levelInit.LastEpisodeName, playerDied);
		if (seriesIndex >= 0) {
			mainMenu->SwitchToSection<Menu::HighscoresSection>(seriesIndex, levelInit.Difficulty,
				levelInit.IsReforged, levelInit.CheatsUsed, levelInit.ElapsedMilliseconds, *firstPlayer);
		}
	}

	SetStateHandler(Death::move(mainMenu));
}

void GameEventHandler::WriteCacheDescriptor(StringView path, std::uint64_t currentVersion, std::int64_t animsModified)
{
	auto so = fs::Open(path, FileAccess::Write);
	so->WriteValueAsLE<std::uint64_t>(0x2095A59FF0BFBBEF);	// Signature
	so->WriteValue<std::uint8_t>(ContentFileType::CacheIndex);
	so->WriteValueAsLE<std::uint16_t>(Compatibility::JJ2Anims::CacheVersion);
	so->WriteValue<std::uint8_t>(0x00);	// Flags
	so->WriteValueAsLE<std::int64_t>(animsModified);
	so->WriteValueAsLE<std::uint16_t>(std::uint16_t(EventType::Count));
	so->WriteValueAsLE<std::uint64_t>(currentVersion);
}

void GameEventHandler::SaveEpisodeEnd(const LevelInitialization& levelInit)
{
	if (levelInit.LastEpisodeName.empty() || levelInit.LastEpisodeName == "unknown"_s) {
		return;
	}

	const PlayerCarryOver* firstPlayer;
	std::size_t playerCount = levelInit.GetPlayerCount(&firstPlayer);

	PreferencesCache::RemoveEpisodeContinue(levelInit.LastEpisodeName);

	if (playerCount > 0) {
		auto* prevEnd = PreferencesCache::GetEpisodeEnd(levelInit.LastEpisodeName);

		bool shouldSaveEpisodeEnd = (prevEnd == nullptr);
		if (!shouldSaveEpisodeEnd) {
			switch (PreferencesCache::OverwriteEpisodeEnd) {
				// Don't overwrite existing data in multiplayer/split-screen
				default: shouldSaveEpisodeEnd = (playerCount == 1); break;
				case EpisodeEndOverwriteMode::NoCheatsOnly: shouldSaveEpisodeEnd = (playerCount == 1 && !levelInit.CheatsUsed); break;
				case EpisodeEndOverwriteMode::HigherScoreOnly: shouldSaveEpisodeEnd = (playerCount == 1 && !levelInit.CheatsUsed && firstPlayer->Score >= prevEnd->Score); break;
			}
		}

		if (shouldSaveEpisodeEnd) {
			auto* episodeEnd = PreferencesCache::GetEpisodeEnd(levelInit.LastEpisodeName, true);
			episodeEnd->Flags = EpisodeContinuationFlags::IsCompleted;
			if (levelInit.CheatsUsed) {
				episodeEnd->Flags |= EpisodeContinuationFlags::CheatsUsed;
			}

			episodeEnd->Lives = firstPlayer->Lives;
			episodeEnd->Score = firstPlayer->Score;
			episodeEnd->ElapsedMilliseconds = levelInit.ElapsedMilliseconds;
			std::memcpy(episodeEnd->Gems, firstPlayer->Gems, sizeof(firstPlayer->Gems));
			std::memcpy(episodeEnd->Ammo, firstPlayer->Ammo, sizeof(firstPlayer->Ammo));
			std::memcpy(episodeEnd->WeaponUpgrades, firstPlayer->WeaponUpgrades, sizeof(firstPlayer->WeaponUpgrades));
		}
	}

	PreferencesCache::Save();
}

void GameEventHandler::SaveEpisodeContinue(const LevelInitialization& levelInit)
{
	if (levelInit.LevelName.empty()) {
		return;
	}

	auto p = levelInit.LevelName.partition('/');
	bool isLocalSession = levelInit.IsLocalSession;
#if defined(WITH_MULTIPLAYER)
	// Its levels are changed as the ones of an online session
	isLocalSession |= ((MpGameMode)levelInit.LocalMultiplayerGameMode == MpGameMode::Cooperation);
#endif
	if (!isLocalSession || p[0] == "unknown"_s || levelInit.LevelName == "prince/trainer"_s) {
		return;
	}

	std::optional<Episode> currentEpisode = ContentResolver::Get().GetEpisode(p[0]);
	if (!currentEpisode || currentEpisode->FirstLevel == p[2]) {
		return;
	}

	const PlayerCarryOver* firstPlayer;
	std::size_t playerCount = levelInit.GetPlayerCount(&firstPlayer);

	// Save continue for single-player and local cooperation (splitscreen co-op is episodic and resumable); the other
	// local multiplayer modes aren't episodic and online sessions already returned above
	bool saveContinue = (playerCount == 1);
#if defined(WITH_MULTIPLAYER)
	if (!saveContinue && (MpGameMode)levelInit.LocalMultiplayerGameMode == MpGameMode::Cooperation) {
		saveContinue = true;
	}
#endif
	if (saveContinue) {
		auto* episodeContinue = PreferencesCache::GetEpisodeContinue(p[0], true);
		episodeContinue->LevelName = p[2];
		episodeContinue->State.Flags = EpisodeContinuationFlags::None;
		if (levelInit.CheatsUsed) {
			episodeContinue->State.Flags |= EpisodeContinuationFlags::CheatsUsed;
		}

		episodeContinue->State.DifficultyAndPlayerType = ((std::int32_t)levelInit.Difficulty & 0x0f) | (((std::int32_t)firstPlayer->Type & 0x0f) << 4);
		episodeContinue->State.Lives = firstPlayer->Lives;
		episodeContinue->State.FireTicks = firstPlayer->FireTicks;
		episodeContinue->State.Score = firstPlayer->Score;
		episodeContinue->State.ElapsedMilliseconds = levelInit.ElapsedMilliseconds;
		std::memcpy(episodeContinue->State.Gems, firstPlayer->Gems, sizeof(firstPlayer->Gems));
		std::memcpy(episodeContinue->State.Ammo, firstPlayer->Ammo, sizeof(firstPlayer->Ammo));
		std::memcpy(episodeContinue->State.WeaponUpgrades, firstPlayer->WeaponUpgrades, sizeof(firstPlayer->WeaponUpgrades));

		PreferencesCache::TutorialCompleted = true;
		PreferencesCache::Save();
	} else if (!PreferencesCache::TutorialCompleted) {
		PreferencesCache::TutorialCompleted = true;
		PreferencesCache::Save();
	}
}

void GameEventHandler::ExtractPakFile(StringView pakFile, StringView targetPath)
{
	PakFile pak(pakFile);
	if (!pak.IsValid()) {
		LOGE("Invalid .pak file specified");
		return;
	}

	LOGI("Extracting files from \"{}\" to \"{}\"...", pakFile, targetPath);

	std::int32_t successCount = 0, errorCount = 0;
	auto extractTo = [&](Stream& sourceFile, StringView path) {
		auto targetFilePath = fs::CombinePath(targetPath, path);
		fs::CreateDirectories(fs::GetDirectoryName(targetFilePath));
		auto targetFile = fs::Open(targetFilePath, FileAccess::Write);
		if (targetFile->IsValid()) {
			sourceFile.CopyTo(*targetFile);
			successCount++;
		} else {
			LOGE("Failed to create target file \"{}\"", targetFilePath);
			errorCount++;
		}
	};

	if (pak.IsHashIndexed()) {
		// Only hashes of the paths are there, as in all packages the game makes, so the names come from what the game converts
		// and from its own content, which can be packed too
		HashMap<std::uint64_t, String> knownPaths;
		auto addPath = [&knownPaths](String path) {
			std::uint64_t hash = PakFile::GetHashedPath(path);
			knownPaths.emplace(hash, Death::move(path));
		};
		using Compatibility::AnimSetMapping;
		using Compatibility::JJ2Version;
		static constexpr JJ2Version Versions[] = {
			JJ2Version::BaseGame, JJ2Version::TSF, JJ2Version::HH, JJ2Version::CC, JJ2Version::BaseGame | JJ2Version::SharewareDemo, JJ2Version::PlusExtension
		};
		for (JJ2Version version : Versions) {
			for (const String& path : AnimSetMapping::GetAnimMapping(version).GetAssetPaths()) {
				addPath(path + ".aura"_s);
			}
			for (const String& path : AnimSetMapping::GetSampleMapping(version).GetAssetPaths()) {
				addPath(path + ".wav"_s);
			}
		}
		for (StringView path : { "Animations/UI/menu16.aura"_s, "Animations/UI/menu32.aura"_s, "Animations/UI/menu128.aura"_s,
				"Cinematics/intro.j2sfx"_s, "Cinematics/ending.j2sfx"_s }) {
			addPath(path);
		}
		StringView contentPath = ContentResolver::Get().GetContentPath();
		SmallVector<String> directories;
		directories.push_back("Animations"_s);
		directories.push_back("Metadata"_s);
		for (std::size_t i = 0; i < directories.size(); i++) {
			String directory = directories[i];
			for (StringView item : fs::Directory(fs::CombinePath(contentPath, directory))) {
				String path = directory + '/' + fs::GetFileName(item);
				if (fs::DirectoryExists(item)) {
					directories.push_back(Death::move(path));
				} else {
					addPath(Death::move(path));
				}
			}
		}

		std::int32_t unknownCount = 0;
		for (std::uint64_t hash : pak.GetHashedPaths()) {
			auto sourceFile = pak.OpenFile(hash);
			if (sourceFile == nullptr) {
				LOGE("File 0x{:.16x} cannot be opened", hash);
				errorCount++;
				continue;
			}
			auto it = knownPaths.find(hash);
			if (it != knownPaths.end()) {
				extractTo(*sourceFile, it->second);
			} else {
				extractTo(*sourceFile, Death::format("Unknown/{:.16x}", hash));
				unknownCount++;
			}
		}
		if (unknownCount > 0) {
			LOGW("{} files have no known name, they were extracted to \"Unknown\" directory", unknownCount);
		}
		LOGI("{} files extracted successfully, {} files failed with error", successCount, errorCount);
		return;
	}

	SmallVector<String> queue;
	queue.emplace_back();	// Root

	for (std::size_t i = 0; i < queue.size(); i++) {
		for (auto childItem : PakFile::Directory(pak, queue[i])) {
			if (!Jazz2::Formats::LevelFile::IsSafeTileSetPath(childItem)) {
				LOGW("File \"{}\" has an unsafe path, skipping it", childItem);
				errorCount++;
				continue;
			}
			auto sourceFile = pak.OpenFile(childItem);
			if (sourceFile != nullptr) {
				extractTo(*sourceFile, childItem);
			} else {
				// Probably directory
				queue.emplace_back(childItem);
			}
		}
	}

	LOGI("{} files extracted successfully, {} files failed with error", successCount, errorCount);
}

#if defined(WITH_LEVEL_PACKS)
bool GameEventHandler::IsLevelPackSwitch(StringView arg, bool& takesValue)
{
	if (arg == "--install-pack"_s || arg == "/install-pack"_s || arg == "--remove-pack"_s || arg == "/remove-pack"_s) {
		takesValue = true;
		return true;
	}
	if (arg == "--list-packs"_s || arg == "/list-packs"_s || arg == "--update-packs"_s || arg == "/update-packs"_s) {
		takesValue = false;
		return true;
	}
	return false;
}

bool GameEventHandler::RunLevelPackCommands(const AppConfiguration& config, bool& handled)
{
	handled = false;
	bool success = true;
	auto& library = LevelPacks::LevelPackLibrary::Get();

	for (std::int32_t i = 0; i < config.GetArgc(); i++) {
		StringView arg = config.GetArgv(i);
		bool takesValue;
		if (!IsLevelPackSwitch(arg, takesValue)) {
			continue;
		}
		if (!handled) {
			handled = true;
#	if defined(DEATH_TRACE) && defined(DEATH_TARGET_WINDOWS)
			theApplication().AttachTraceTarget(Application::ConsoleTarget);
#	endif
			library.CleanUp();
		}
		if (takesValue && i + 1 >= config.GetArgc()) {
			LOGE("\"{}\" needs a value", arg);
			success = false;
			continue;
		}

		if (arg == "--install-pack"_s || arg == "/install-pack"_s) {
			StringView source = config.GetArgv(++i);
			if (!fs::IsReadableFile(source)) {
				// Only local files until the level database can be reached
				LOGE("Level pack \"{}\" cannot be found, downloading it isn't supported yet", source);
				success = false;
				continue;
			}

			std::int32_t lastReported = -1;
			Function<void(float)> report = [&lastReported](float value) {
				std::int32_t percent = std::int32_t(value * 100.0f);
				if (percent / 10 != lastReported / 10) {
					lastReported = percent;
					LOGI("Installing... {}%", percent);
				}
			};
			LevelPacks::LevelPackInfo info;
			String installedId;
			auto result = library.Install(source, info, Compatibility::ConversionProgress(&report), nullptr, &installedId);
			if (result == LevelPacks::LevelPackResult::Success) {
				if (auto pack = library.FindPack(installedId)) {
					LOGI("Level pack \"{}\" was installed as \"{}\"", pack->Title, pack->Id);
					for (const auto& level : pack->Levels) {
						LOGI("  {} - {}", level.Name, level.DisplayName);
					}
					for (const String& missing : pack->MissingAssets) {
						LOGW("  Missing \"{}\"", missing);
					}
				}
			} else {
				LOGE("Level pack \"{}\" cannot be installed: {}", source, LevelPacks::LevelPackLibrary::GetResultDescription(result));
				success = false;
			}
		} else if (arg == "--remove-pack"_s || arg == "/remove-pack"_s) {
			StringView id = config.GetArgv(++i);
			if (id.hasPrefix('+')) {
				id = LevelPacks::LevelPackLibrary::GetPackId(id);
			}
			auto result = library.Remove(id);
			if (result == LevelPacks::LevelPackResult::Success) {
				LOGI("Level pack \"{}\" was removed", id);
			} else {
				LOGE("Level pack \"{}\" cannot be removed: {}", id, LevelPacks::LevelPackLibrary::GetResultDescription(result));
				success = false;
			}
		} else if (arg == "--list-packs"_s || arg == "/list-packs"_s) {
			auto packs = library.GetPacks();
			LOGI("{} level packs installed", packs.size());
			for (const auto& pack : packs) {
				LOGI("{} - {} ({} levels, {} episodes)", pack->Id, pack->Title, pack->Levels.size(), pack->Episodes.size());
				for (const auto& episode : pack->Episodes) {
					LOGI("  Episode {}/ - {}", episode.Name, episode.DisplayName);
				}
				for (const auto& level : pack->Levels) {
					LOGI("  {} - {}", level.Name, level.DisplayName);
				}
			}
		} else {
			LOGE("Level packs cannot be updated yet, the level database cannot be reached");
			success = false;
		}
	}
	return success;
}
#endif

#if defined(DEATH_TARGET_ANDROID) || defined(WITH_LIBRETRO)
std::unique_ptr<IAppEventHandler> CreateAppEventHandler()
{
	return std::make_unique<GameEventHandler>();
}
#elif defined(DEATH_TARGET_WINDOWS_RT)
int APIENTRY wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR pCmdLine, int nCmdShow)
{
	return UwpApplication::Run([]() -> std::unique_ptr<IAppEventHandler> {
		return std::make_unique<GameEventHandler>();
	});
}
#elif defined(DEATH_TARGET_WINDOWS) && !defined(WITH_QT5)
#	if defined(WITH_MULTIPLAYER) && defined(DEDICATED_SERVER)
int wmain(int argc, wchar_t* argv[])
{
	return MainApplication::Run([]() -> std::unique_ptr<IAppEventHandler> {
		return std::make_unique<GameEventHandler>();
	}, argc, argv);
}
#	else
int APIENTRY wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR pCmdLine, int nCmdShow)
{
	return MainApplication::Run([]() -> std::unique_ptr<IAppEventHandler> {
		return std::make_unique<GameEventHandler>();
	}, __argc, __wargv);
}
#	endif
#else
#if defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX)
int PrintVersion(bool logoVisible)
{
	if (logoVisible) {
		static const char Copyright[] = "© 2016-" NCINE_BUILD_YEAR " Dan R.";
		static const char Reset[] = "\033[0m";
		static const char Bold[] = "\033[1m";
		static const char Faint[] = "\033[2m";

		constexpr std::size_t LogoWidth = 58;

		char padding[(LogoWidth / 2) + 2];
		std::size_t paddingLength = (LogoWidth - (arraySize(NCINE_APP_NAME) - 1) - 1 - (arraySize(NCINE_VERSION) - 1) + 1) / 2;
		for (std::size_t j = 0; j < paddingLength; j++) {
			padding[j] = ' ';
		}
		padding[paddingLength] = '\0';
		fprintf(stdout, "%s%s%s %s%s%s\n", padding, Reset, NCINE_APP_NAME, Bold, NCINE_VERSION, Reset);

		paddingLength = (LogoWidth - (arraySize(Copyright) - 1) + 1) / 2;
		for (std::size_t j = 0; j < paddingLength; j++) {
			padding[j] = ' ';
		}
		padding[paddingLength] = '\0';
		fprintf(stdout, "%s%s%s%s%s\n\n", padding, Reset, Faint, Copyright, Reset);
	} else {
		fputs(NCINE_APP_NAME " " NCINE_VERSION "\n", stdout);
	}
	return 0;
}
#endif

#if defined(DEATH_TARGET_IOS)
// SDL2 owns the process entry point on iOS: its SDL2main starts the UIApplication and calls this function
// (renamed to `SDL_main` by the header) from the application delegate once UIKit is up
#	include <SDL_main.h>
#endif

int main(int argc, char** argv)
{
#if !defined(DEATH_TARGET_SWITCH)
	bool logoVisible = false;
#	if defined(DEATH_TRACE) && (defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX))
	bool hasVirtualTerminal = ::isatty(1);
	if (hasVirtualTerminal) {
		const char* term = ::getenv("TERM");
		if (term != nullptr && (strstr(term, "truecolor") || strstr(term, "24bit") ||
			strstr(term, "256color") || strstr(term, "rxvt-xpm"))) {
			fwrite(TermLogo, sizeof(unsigned char), arraySize(TermLogo), stdout);
			logoVisible = true;
		}
	}
#	endif
#	if defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX)
	for (std::size_t i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--version") == 0) {
			// Just print current version below the logo and quit
			return PrintVersion(logoVisible);
		}
	}
#	endif
#endif

	return MainApplication::Run([]() -> std::unique_ptr<IAppEventHandler> {
		return std::make_unique<GameEventHandler>();
	}, argc, argv);
}
#endif