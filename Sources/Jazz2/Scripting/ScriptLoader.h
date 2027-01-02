#pragma once

#if defined(WITH_ANGELSCRIPT) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "PlayerMoveAnalyzer.h"
#include "../../Main.h"
#include "../../nCine/Base/HashMap.h"
#include "../../nCine/Base/TimeStamp.h"

#include <angelscript.h>

#include <atomic>
#include <memory>

#include <Containers/Array.h>
#include <Containers/SmallVector.h>
#include <Containers/String.h>
#include <Containers/StringView.h>

using namespace Death::Containers;
using namespace Death::Containers::Literals;
using namespace nCine;

namespace Jazz2::Scripting
{
	class CScriptArray;

	/**
		@brief Script context type
		
		Identifies the dialect of a loaded script part as it is processed, distinguishing legacy
		JJ2+ compatible scripts from standard Jazz² Resurrection scripts, as well as parts that are
		unsupported or were already included. It is reported per file and may be refined by `#pragma`
		directives.
	*/
	enum class ScriptContextType {
		/** @brief Unknown/unsupported script part */
		Unknown,
		/** @brief Already included script part */
		AlreadyIncluded,
		/** @brief Legacy (JJ2+ compatible) script part */
		Legacy,
		/** @brief Standard (Jazz² Resurrection compatible) script part */
		Standard
	};

	/**
		@brief Result of @ref ScriptLoader::Build()
		
		Reports the outcome of compiling the main script module, mirroring the underlying **AngelScript**
		return codes for success and the various failure conditions such as an invalid engine
		configuration, a failed build, a build already in progress or missing compiler support.
	*/
	enum class ScriptBuildResult {
		/** @brief The engine succeeded */
		Success = asSUCCESS,
		/** @brief The engine configuration is invalid */
		InvalidConfiguration = asINVALID_CONFIGURATION,
		/** @brief The script failed to build */
		BuildFailed = asERROR,
		/** @brief Another thread is currently building */
		BuildInProgress = asBUILD_IN_PROGRESS,
		/** @brief It was not possible to initialize at least one of the global variables */
		InitGlobalVarsFailed = asINIT_GLOBAL_VARS_FAILED,
		/** @brief Compiler support is disabled in the engine */
		NotSupported = asNOT_SUPPORTED,
		/** @brief The code in the module is still being used and and cannot be removed */
		ModuleIsInUse = asMODULE_IS_IN_USE
	};

	/**
		@brief Message of the **AngelScript** compiler

		An error, a warning or an information about a place in a script, as collected by @ref ScriptLoader while
		a sink is set (see @ref ScriptLoader::SetMessageSink()).
	*/
	struct ScriptMessage {
		/** @brief Name of the script section, usually the path of the file */
		String Section;
		/** @brief Line, starting from 1, or 0 if unknown */
		std::int32_t Row;
		/** @brief Column, starting from 1, or 0 if unknown */
		std::int32_t Column;
		/** @brief Error, warning or information */
		asEMsgType Type;
		/** @brief Text of the message */
		String Text;
	};

	/**
		@brief What a script module is built from

		Filled by @ref ScriptLoader::Collect() with the preprocessed files of a script and the code the game adds in
		place of includes, then by @ref ScriptLoader::OnAddGameSections() with the code the game declares itself. The
		same input builds the module of a level, a module built again by hot reload and a checked script.
	*/
	struct ScriptBuildInput
	{
		/** @brief Script section */
		struct Section {
			/** @brief Name, usually the path of the file */
			String Name;
			/** @brief Code */
			String Code;
		};

#if defined(WITH_ANGELSCRIPT_HOT_RELOAD) || defined(DOXYGEN_GENERATING_OUTPUT)
		/** @brief File of a script watched for changes */
		struct WatchedFile {
			/** @brief Absolute path */
			String Path;
			/** @brief Original the file is a copy of, its changes are copied over the file, or empty */
			String Original;
			/** @brief Modification time of the file when it was read */
			std::int64_t LastModified;
			/** @brief Modification time of the original when the file was read */
			std::int64_t OriginalLastModified;
			/** @brief Modification time of the file at the previous check */
			std::int64_t PolledLastModified;
			/** @brief Modification time of the original at the previous check */
			std::int64_t PolledOriginalLastModified;
		};
#endif

		ScriptBuildInput()
			: ContextType(ScriptContextType::Unknown) {}

		/** @brief Sections in the order they're added to the module */
		SmallVector<Section, 0> Sections;
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD) || defined(DOXYGEN_GENERATING_OUTPUT)
		/** @brief Files read from the disk */
		SmallVector<WatchedFile, 0> WatchedFiles;
#endif
		/** @brief Context type of the script */
		ScriptContextType ContextType;
	};

#if defined(WITH_ANGELSCRIPT_HOT_RELOAD) || defined(DOXYGEN_GENERATING_OUTPUT)
	/**
		@brief Result of @ref ScriptLoader::HotReload()

		The script is built again from its files, the running module gets the new code only if nothing else than code
		changed, otherwise it keeps running the code it had.
	*/
	enum class HotReloadResult {
		/** @brief The running module runs the new code */
		Reloaded,
		/** @brief The script has errors, the module keeps its code */
		BuildFailed,
		/** @brief Types or the context of the script changed, the level has to be loaded again */
		NotSupported
	};
#endif

	/**
		@brief Keeps memory freed by a script valid until the script returns

		A function of a container or of a value of any type can run a script (a constructor, a destructor), which can destroy the
		very thing the function works with. What the scripts free while an instance of this class exists is given back only after
		the outermost call of the script ends, so also a reference the function returns to the script stays valid.
	*/
	class ScriptMemoryScope
	{
	public:
		/** @brief Does nothing if @p isNeeded is `false`, the memory has to be given back at once if no script can run */
		explicit ScriptMemoryScope(bool isNeeded);
		~ScriptMemoryScope();

		ScriptMemoryScope(const ScriptMemoryScope&) = delete;
		ScriptMemoryScope& operator=(const ScriptMemoryScope&) = delete;

		/** @brief Allocates memory of the scripts, `nullptr` if there's none left */
		static void* Allocate(std::size_t size);
		/** @brief Frees memory of the scripts */
		static void Free(void* ptr);
		/** @brief Gives back what is kept if no script runs anymore */
		static void OnScriptReturned();

	private:
		bool _isNeeded;
	};

	/**
		@brief Generic **AngelScript** script loader with `#include` and `#pragma` directive support
	
		@experimental
	*/
	class ScriptLoader
	{
	public:
		/** @brief Returns @ref ScriptLoader instance from active **AngelScript** context if exists */
		template<typename T = ScriptLoader, class = typename std::enable_if<std::is_base_of<ScriptLoader, T>::value>::type>
		static T* FromActiveContext() {
			auto* ctx = asGetActiveContext();
			DEATH_ASSERT(ctx != nullptr, "Active context is not set", nullptr);
			// The user data of the engine is behind its lock, which every call of the script to the game would take
			asIScriptEngine* engine = ctx->GetEngine();
			if (engine != _lastEngine) {
				_lastEngine = engine;
				_lastOwner = engine->GetUserData(EngineToOwner);
			}
			return static_cast<T*>(_lastOwner);
		}
		/** @brief Logs the exception a call of a script ended with, only a few times for each line of the script */
		static void LogException(asIScriptContext* ctx);

		ScriptLoader();
		virtual ~ScriptLoader();

		/** @brief Returns **AngelScript** engine */
		asIScriptEngine* GetEngine() const {
			return _engine;
		}

		/** @brief Returns **AngelScript** main module */
		asIScriptModule* GetMainModule() const {
			return _module;
		}

		/** @brief Returns context type */
		ScriptContextType GetContextType() const {
			return _scriptContextType;
		}

		/**
		 * @brief Returns type information of a declaration, looked up only the first time
		 *
		 * For a type the game creates objects of while the script runs, e.g. `array<uint8>`. The type stays valid as long
		 * as the loader, also across a hot reload. Returns `nullptr` if there's no such type.
		 */
		asITypeInfo* GetCachedTypeInfo(const char* decl);
		/**
		 * @brief Runs a step of the garbage collector of the scripts in a tick, once
		 *
		 * From the first call on, the scripts don't collect their garbage after every call, which runs hundreds of times
		 * in a tick. The step is as long as the objects the collector got since the previous one ask for, another call
		 * in the same tick does nothing. Must not be called while the script runs.
		 */
		void RunGarbageCollectionStep(std::int32_t tick);

		/** @brief Returns where a file really is, through junctions and symbolic links, with the letter case of the file system */
		static String RealPath(StringView path);
		/** @brief Returns a path for comparisons, real and absolute with forward slashes, without letter case on Windows and Apple */
		static String NormalizePath(StringView path);

		/**
		 * @brief Returns how the script can influence the movement of players
		 *
		 * Decided from the compiled code, so it includes also calls the script never gets to. Used by the anti-cheat of
		 * a server, see @ref PlayerMoveAnalyzer.
		 */
		const PlayerMoves& GetPlayerMoves() const {
			return _playerMoves;
		}
		/** @brief Returns a number that changes with @ref GetPlayerMoves(), the script can be reloaded */
		std::uint32_t GetPlayerMovesRevision() const {
			return _playerMovesRevision;
		}

	protected:
		/**
		 * @brief Reads a script file and the files it includes, preprocessed, into @p input
		 *
		 * Returns the context type of the script, also in @ref ScriptBuildInput::ContextType, or
		 * @ref ScriptContextType::Unknown if a file can't be read.
		 */
		ScriptContextType Collect(StringView path, const HashMap<String, bool>& definedSymbols, ScriptBuildInput& input);
		/** @brief Adds code of the game to the script being collected (in place of an include), only once by its name, returns `false` if it's there already */
		bool AddScriptSection(const char* name, StringView code);
		/** @brief Builds the main module from @p input and extracts metadata, the sections of the game are added to it first */
		ScriptBuildResult Build(ScriptBuildInput& input);
		/**
		 * @brief Reads a script file of an additional module, see @ref Collect()
		 *
		 * The main module stays what it was collected from for hot reload.
		 */
		ScriptContextType CollectAdditional(StringView path, const HashMap<String, bool>& definedSymbols, ScriptBuildInput& input);
		/**
		 * @brief Builds another module that runs next to the main one and shares everything the game registered with it
		 *
		 * The name has to differ from the ones of other modules. Returns `nullptr` if it can't be built. The module has no
		 * metadata and it isn't reloaded.
		 */
		asIScriptModule* BuildAdditional(const char* name, ScriptBuildInput& input);
		/** @brief Returns the compiled code of the main module, which can be loaded into another one, or an empty array */
		Array<std::uint8_t> SaveMainModule() const;
		/** @brief Sets context type */
		void SetContextType(ScriptContextType value);

		/** @brief Returns metadata for specified type */
		ArrayView<String> GetMetadataForType(std::int32_t typeId);
		/** @brief Returns metadata for specified function */
		ArrayView<String> GetMetadataForFunction(asIScriptFunction* func);
		/** @brief Returns metadata for specified variable */
		ArrayView<String> GetMetadataForVariable(std::int32_t varIdx);
		/** @brief Returns metadata for specified property */
		ArrayView<String> GetMetadataForTypeProperty(std::int32_t typeId, std::int32_t varIdx);
		/** @brief Returns metadata for specified method */
		ArrayView<String> GetMetadataForTypeMethod(std::int32_t typeId, asIScriptFunction* method);

		/** @brief Called when `#include` directive is encountered in a script file */
		virtual String OnProcessInclude(StringView includePath, StringView scriptPath) = 0;
		/** @brief Called when `#pragma` directive is encountered in a script file */
		virtual void OnProcessPragma(StringView content, ScriptContextType& contextType) = 0;
		/** @brief Called before a script file is read, returns `true` with @p content to use it instead of the file, which then needn't exist */
		virtual bool OnReadScript(StringView absolutePath, String& content);
		/** @brief Called with the preprocessed text of each script file just before it's collected */
		virtual void OnScriptSectionAdded(StringView content) {}
		/** @brief Called when a context is taken for a call of a script */
		virtual void OnContextRequested(asIScriptContext* ctx) {}
		/** @brief Called when a context isn't needed anymore */
		virtual void OnContextReturned(asIScriptContext* ctx) {}
		/** @brief Adds the code the game declares for the context of @p input into its sections, called on every build */
		virtual void OnAddGameSections(ScriptBuildInput& input) {}
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD) || defined(DOXYGEN_GENERATING_OUTPUT)
		/** @brief Returns the file a script file is a copy of, its changes are copied over it for hot reload */
		virtual String OnFindOriginalFile(StringView absolutePath);
#endif

		/** @brief Creates a relative path */
		static String MakeRelativePath(StringView path, StringView relativeToFile);

		/**
		 * @brief Sets how long one call of the script can take, in seconds
		 *
		 * A script that takes longer (an endless loop) is stopped for good, all its functions end at their start then,
		 * and @ref OnScriptStopped() is called. The running script isn't slowed down, a thread only looks at it once
		 * a second. Not measured while the script is debugged. Does nothing without `WITH_THREADS`.
		 */
		void SetTimeLimit(std::uint32_t seconds);
		/** @brief Measures the time limit from the beginning again, for more calls of the script made with one context */
		void RestartTimeLimit()
		{
#if defined(WITH_THREADS)
			if (_contextDepth == 1) {
				_callSerial.store(_callSerial.load(std::memory_order_relaxed) + 2, std::memory_order_relaxed);
			}
#endif
		}
		/** @brief Ends all functions of the script at their start from now on, also destructors of its objects */
		void StopScript();
		/** @brief Called once the script was stopped, because it exceeded the limit set by @ref SetTimeLimit() */
		virtual void OnScriptStopped() {}

		/** @brief Collects the messages of the compiler into @p sink too, `nullptr` stops it */
		void SetMessageSink(SmallVectorImpl<ScriptMessage>* sink);

#if defined(WITH_ANGELSCRIPT_HOT_RELOAD) || defined(DOXYGEN_GENERATING_OUTPUT)
		/**
		 * @brief Returns `true` if files of the script changed since they were read and didn't change since the previous check
		 *
		 * An editor can save a file in more steps, so the script is reloaded once its files settled. A changed original
		 * is copied over its copy then.
		 */
		bool HaveScriptFilesChanged();
		/**
		 * @brief Collects the script again from its files and applies the changes to the running module
		 *
		 * The functions keep their identity and the global variables and the objects their values, so hooks the caller
		 * looked up stay valid. Added functions and global variables become a part of the module. The errors, or what
		 * couldn't be reloaded, are in @p messages. Must not be called while the script runs.
		 * @param changedCount  Number of functions with changed code
		 * @param addedCount    Number of added functions and global variables
		 */
		HotReloadResult HotReload(SmallVectorImpl<ScriptMessage>& messages, std::uint32_t& changedCount, std::uint32_t& addedCount);
#endif

	private:
		/** @brief Updates the value returned by @ref GetPlayerMoves() after the main module was built */
		void UpdatePlayerMoves();

		enum class MetadataType {
			Unknown,
			Type,
			Function,
			Variable,
			VirtualProperty,
			FunctionOrVariable
		};

#ifndef DOXYGEN_GENERATING_OUTPUT
		// Doxygen 1.12.0 outputs also private structs/unions even if it shouldn't
		struct RawMetadataDeclaration {
			RawMetadataDeclaration(SmallVectorImpl<String>&& m, String n, String d, MetadataType t, String c, String ns)
				: Metadata(Death::move(m)), Name(Death::move(n)), Declaration(Death::move(d)),
					Type(t), ParentClass(Death::move(c)), Namespace(Death::move(ns)) {}

			SmallVector<String, 0> Metadata;
			String Name;
			String Declaration;
			MetadataType Type;
			String ParentClass;
			String Namespace;
		};

		struct ClassMetadata {
			HashMap<std::int32_t, Array<String>> FuncMetadataMap;
			HashMap<std::int32_t, Array<String>> VarMetadataMap;
		};
#endif

		static constexpr asPWORD EngineToOwner = 0;

		// The engine FromActiveContext() last saw and its owner
		static asIScriptEngine* _lastEngine;
		static void* _lastOwner;

		asIScriptEngine* _engine;
		asIScriptModule* _module;
		// Modules of BuildAdditional()
		SmallVector<asIScriptModule*, 0> _additionalModules;
		ScriptContextType _scriptContextType;
		SmallVector<asIScriptContext*, 4> _contextPool;
#if defined(WITH_THREADS)
		struct Watchdog;
		// Stops the script when it runs for too long, see SetTimeLimit()
		std::unique_ptr<Watchdog> _watchdog;
		// Changes with every outermost call of the script, odd while it runs
		std::atomic<std::uint32_t> _callSerial;
		// Nesting of the requested contexts
		std::uint32_t _contextDepth;
		std::atomic<bool> _timeLimitExceeded;
		bool _stopReported;
#endif
		// Nesting of the contexts being timed for the performance overlay, only the outermost one is measured
		std::uint32_t _timedContextDepth;
		TimeStamp _timedContextStart;
		// Objects the garbage collector got until the previous step and its tick, see RunGarbageCollectionStep()
		asUINT _gcObjectsSeen;
		std::int32_t _gcTick;
		// Types of GetCachedTypeInfo(), each holds a reference
		SmallVector<std::pair<String, asITypeInfo*>, 0> _cachedTypeInfos;

		HashMap<String, bool> _includedFiles;
		SmallVector<RawMetadataDeclaration, 0> _foundDeclarations;
		HashMap<std::int32_t, Array<String>> _typeMetadataMap;
		HashMap<std::int32_t, Array<String>> _funcMetadataMap;
		HashMap<std::int32_t, Array<String>> _varMetadataMap;
		HashMap<std::int32_t, ClassMetadata> _classMetadataMap;
		SmallVectorImpl<ScriptMessage>* _messageSink;
		std::uint32_t _messageCount;
		// Number of exceptions by the function and the line, see LogException()
		HashMap<std::uint64_t, std::uint32_t> _exceptionCounts;
		// The input Collect() reads the files into
		ScriptBuildInput* _collecting;
		std::int32_t _includeDepth;
		// See GetPlayerMoves()
		PlayerMoves _playerMoves;
		std::uint32_t _playerMovesRevision;
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD)
		// What the main module was collected from, HotReload() collects it again
		String _collectedPath;
		HashMap<String, bool> _collectedSymbols;
		SmallVector<ScriptBuildInput::WatchedFile, 0> _watchedFiles;
#	if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		// Change notifications of the directories of the watched files, the files are looked at only after one, see HaveScriptFilesChanged()
		SmallVector<void*, 2> _watchNotifications;
		bool _watchNotificationsOpened;
		// A change was seen, the files are looked at again in the next check until they settle
		bool _watchCheckPending;
#	endif
#endif

		ScriptContextType AddScriptFromFile(StringView path, const HashMap<String, bool>& definedSymbols);
		// Adds the sections of the game and builds the input into the module, from the bytecode cache if it can
		ScriptBuildResult BuildInto(asIScriptModule* target, ScriptBuildInput& input);
#if defined(WITH_ANGELSCRIPT_BYTECODE_CACHE)
		String GetBytecodeCachePath(const ScriptBuildInput& input) const;
		bool LoadBytecode(StringView path);
		void SaveBytecode(StringView path);
#endif
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD) && defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		void CloseWatchNotifications();
#endif
		// Returns the class and the length of the token at a position, nothing at the end of the script
		asETokenClass ParseToken(StringView scriptContent, std::int32_t pos, asUINT& len) const;
		std::int32_t ExcludeCode(String& scriptContent, std::int32_t pos);
		std::int32_t SkipStatement(String& scriptContent, std::int32_t pos);
		std::int32_t ExtractMetadata(MutableStringView scriptContent, std::int32_t pos, SmallVectorImpl<String>& metadata);
		std::int32_t ExtractDeclaration(StringView scriptContent, std::int32_t pos, String& name, String& declaration, MetadataType& type);

		static asIScriptContext* RequestContextCallback(asIScriptEngine* engine, void* param);
		static void ReturnContextCallback(asIScriptEngine* engine, asIScriptContext* ctx, void* param);
#if defined(WITH_THREADS)
		void ReportStopped(asIScriptContext* ctx);
#endif

		void Message(const asSMessageInfo& msg);
	};

	/**
		@brief Work around the scripts shown in the performance overlay, see @ref ScriptPhaseTimer

		The time of the calls of the scripts themselves is the counter `Script`, these are what the game does for them.
	*/
	enum class ScriptPhase {
		/** @brief The objects and the players synced with the scripts before and after their calls, `Script sync` */
		Sync,
		/** @brief The particles of the scripts moved and made ready to be drawn, `Script particles` */
		Particles,
		/** @brief What the scripts drew in the level drawn in a frame, `Script draw` */
		Draw
	};

	/**
		@brief Measures a phase of the work around the scripts for the performance overlay

		Adds the time from its construction to its destruction to the counter of the phase (see @ref ScriptPhase), only
		while @ref nCine::FrameStatistics collects. The calls of the scripts made in the meantime are in both counters.
	*/
	class ScriptPhaseTimer
	{
	public:
		/** @brief Starts measuring a phase */
		explicit ScriptPhaseTimer(ScriptPhase phase);
		~ScriptPhaseTimer();

		ScriptPhaseTimer(const ScriptPhaseTimer&) = delete;
		ScriptPhaseTimer& operator=(const ScriptPhaseTimer&) = delete;

	private:
		// Name of the counter, `nullptr` while nothing is measured
		const char* _name;
		TimeStamp _start;
	};
}

#endif