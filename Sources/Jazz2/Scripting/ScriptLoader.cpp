#if defined(WITH_ANGELSCRIPT)

#include <CommonWindows.h>

#include "ScriptLoader.h"
#include "ScriptDebugger.h"
#include "../ContentResolver.h"
#include "../../nCine/Base/FrameStatistics.h"

#include <angelscript_death.h>

#include <Environment.h>
#include <Base/Format.h>
#include <Containers/GrowableArray.h>
#include <Containers/StringConcatenable.h>
#include <IO/FileSystem.h>
#include <Utf8.h>
#if defined(WITH_THREADS)
#	include <Threading/Event.h>
#	include <Threading/Spinlock.h>
#	include <Threading/Thread.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cwchar>
#include <mutex>

#if defined(DEATH_TARGET_EMSCRIPTEN)
#	include <emscripten/stack.h>
#endif

using namespace Death::IO;
#if defined(WITH_THREADS)
using namespace Death::Threading;
#endif

namespace Jazz2::Scripting
{
	namespace
	{
		// Limits of what is collected from a script before it's compiled, it can come from any server
		constexpr std::size_t MaxNamespaceLength = 1024;
		constexpr std::size_t MaxDeclarationLength = 4096;
		constexpr std::int32_t MaxIncludeDepth = 64;
	}

	asIScriptEngine* ScriptLoader::_lastEngine = nullptr;
	void* ScriptLoader::_lastOwner = nullptr;

#if defined(WITH_THREADS)
	struct ScriptLoader::Watchdog
	{
		static constexpr std::uint32_t PollMs = 1000;
		// Native code can call more functions of the script in a row, each has to be aborted
		static constexpr std::uint32_t AbortPollMs = 10;

		Watchdog(ScriptLoader* owner)
			: Owner(owner), LimitPolls(UINT32_MAX) {}

		~Watchdog()
		{
			Exit.SetEvent();
			Worker.Join();
		}

		void Run()
		{
			std::uint32_t lastSerial = 0, polls = 0, waitMs = PollMs;
			while (!Exit.Wait(waitMs)) {
				std::uint32_t serial = Owner->_callSerial.load(std::memory_order_relaxed);
				bool isWatched = ((serial & 1) != 0);
#if defined(WITH_ANGELSCRIPT_DEBUGGER)
				isWatched = (isWatched && !ScriptDebugger::IsEnabled());
#endif
				if (!isWatched || serial != lastSerial) {
					lastSerial = serial;
					polls = 0;
					waitMs = PollMs;
					continue;
				}
				// The polls are counted instead of the time, so nothing is stopped after the computer was asleep
				if (++polls < LimitPolls.load(std::memory_order_relaxed)) {
					continue;
				}
				Owner->_timeLimitExceeded.store(true, std::memory_order_relaxed);
				Owner->StopScript();
				std::unique_lock lock(ContextsLock);
				for (asIScriptContext* ctx : Contexts) {
					ctx->Abort();
				}
				waitMs = AbortPollMs;
			}
		}

		ScriptLoader* Owner;
		std::atomic<std::uint32_t> LimitPolls;
		// All contexts the loader created, they live as long as the loader
		SmallVector<asIScriptContext*, 4> Contexts;
		Spinlock ContextsLock;
		ManualResetEvent Exit;
		Thread Worker;
	};
#endif

	namespace
	{
		// What the scripts freed while a ScriptMemoryScope exists, of each thread that runs them. It has no destructor, the
		// memory of the scripts is freed also when a thread or the game ends.
		struct KeptMemory
		{
			void** Blocks;
			std::uint32_t Count;
			std::uint32_t Capacity;
			std::int32_t ScopeDepth;
		};

		DEATH_THREAD_LOCAL KeptMemory keptMemory;
	}

	ScriptMemoryScope::ScriptMemoryScope(bool isNeeded)
		: _isNeeded(isNeeded)
	{
		if (_isNeeded) {
			keptMemory.ScopeDepth++;
		}
	}

	ScriptMemoryScope::~ScriptMemoryScope()
	{
		// A script that goes on replacing objects in one call would take all the memory
		constexpr std::uint32_t MaxBlocks = 1024 * 1024;

		if (!_isNeeded) {
			return;
		}
		keptMemory.ScopeDepth--;
		if DEATH_UNLIKELY(keptMemory.Count > MaxBlocks) {
			if (asIScriptContext* ctx = asGetActiveContext()) {
				ctx->SetException("Too many objects replaced in one call");
			}
		}
		OnScriptReturned();
	}

	void* ScriptMemoryScope::Allocate(std::size_t size)
	{
		// A script can read variables and objects nobody wrote to yet, and send it to its server. What the game had in that
		// memory before must not be there.
		return std::calloc(1, size);
	}

	void ScriptMemoryScope::Free(void* ptr)
	{
		KeptMemory& kept = keptMemory;
		if DEATH_UNLIKELY(kept.ScopeDepth > 0 && ptr != nullptr) {
			if (kept.Count == kept.Capacity) {
				std::uint32_t capacity = std::max<std::uint32_t>(kept.Capacity * 2, 64);
				void** blocks = static_cast<void**>(std::realloc(kept.Blocks, capacity * sizeof(void*)));
				if (blocks == nullptr) {
					// Lost rather than freed too early
					return;
				}
				kept.Blocks = blocks;
				kept.Capacity = capacity;
			}
			kept.Blocks[kept.Count++] = ptr;
			return;
		}
		std::free(ptr);
	}

	void ScriptMemoryScope::OnScriptReturned()
	{
		KeptMemory& kept = keptMemory;
		if DEATH_LIKELY(kept.Count == 0 || kept.ScopeDepth > 0 || asGetActiveContext() != nullptr) {
			return;
		}
		for (std::uint32_t i = 0; i < kept.Count; i++) {
			std::free(kept.Blocks[i]);
		}
		std::free(kept.Blocks);
		kept.Blocks = nullptr;
		kept.Count = kept.Capacity = 0;
	}

	ScriptLoader::ScriptLoader()
		: _module(nullptr), _scriptContextType(ScriptContextType::Unknown),
#if defined(WITH_THREADS)
			_watchdog(std::make_unique<Watchdog>(this)), _callSerial(0), _contextDepth(0), _timeLimitExceeded(false), _stopReported(false),
#endif
			_timedContextDepth(0), _gcObjectsSeen(0), _gcTick(INT32_MIN),
			_messageSink(nullptr), _messageCount(0), _collecting(nullptr), _includeDepth(0), _playerMovesRevision(0)
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD) && defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
			, _watchNotificationsOpened(false), _watchCheckPending(false)
#endif
	{
		static const std::int32_t memoryResult = asSetGlobalMemoryFunctions(ScriptMemoryScope::Allocate, ScriptMemoryScope::Free);
		static_cast<void>(memoryResult);

		_engine = asCreateScriptEngine();
		_engine->SetEngineProperty(asEP_COPY_SCRIPT_SECTIONS, true);
		_engine->SetEngineProperty(asEP_PROPERTY_ACCESSOR_MODE, 2); // Required to allow chained assignment to properties
		_engine->SetEngineProperty(asEP_MAX_NESTED_CALLS, 32); // The default 100 wouldn't fit in a small stack, e.g. on the web
		_engine->SetEngineProperty(asEP_MAX_STACK_SIZE, 16 * 1024 * 1024); // Endless recursion would take all the memory
		_engine->SetEngineProperty(asEP_MAX_CALL_STACK_SIZE, 100000);
#if ANGELSCRIPT_VERSION >= 23600
		_engine->SetEngineProperty(asEP_IGNORE_DUPLICATE_SHARED_INTF, true);
#endif
		_engine->SetEngineProperty(asEP_COMPILER_WARNINGS, true);
#if defined(WITH_ANGELSCRIPT_DEBUGGER) && !defined(DEATH_DEBUG)
		_engine->SetEngineProperty(asEP_BUILD_WITHOUT_LINE_CUES, !ScriptDebugger::IsEnabled());
#elif !defined(DEATH_DEBUG)
		_engine->SetEngineProperty(asEP_BUILD_WITHOUT_LINE_CUES, true);
#endif
		_engine->SetUserData(this, EngineToOwner);
		_engine->SetContextCallbacks(RequestContextCallback, ReturnContextCallback, this);

		std::int32_t r = _engine->SetMessageCallback(asMETHOD(ScriptLoader, Message), this, asCALL_THISCALL); RETURN_ASSERT(r >= 0);

		_module = _engine->GetModule("Main", asGM_ALWAYS_CREATE); RETURN_ASSERT(_module != nullptr);
	}

	ScriptLoader::~ScriptLoader()
	{
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD) && defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		CloseWatchNotifications();
#endif
		// No code of the script runs anymore, the game it would use is gone
		StopScript();
#if defined(WITH_THREADS)
		_watchdog = nullptr;
#endif
		// Destroying the objects of the script asks for contexts too, not for those released here
		_engine->SetContextCallbacks(nullptr, nullptr, nullptr);
		for (auto ctx : _contextPool) {
			ctx->Release();
		}
		_contextPool.clear();
		for (auto& entry : _cachedTypeInfos) {
			entry.second->Release();
		}

		if (_engine != nullptr) {
			asIScriptEngine* engine = _engine;
#if defined(WITH_ANGELSCRIPT_DEBUGGER)
			ScriptDebugger::OnEngineDestroyed(engine);
#endif
			_engine->ShutDownAndRelease();
			_engine = nullptr;
			if (_lastEngine == engine) {
				_lastEngine = nullptr;
				_lastOwner = nullptr;
			}
		}
	}

	asITypeInfo* ScriptLoader::GetCachedTypeInfo(const char* decl)
	{
		StringView declView = decl;
		for (const auto& entry : _cachedTypeInfos) {
			if (entry.first == declView) {
				return entry.second;
			}
		}
		asITypeInfo* type = _engine->GetTypeInfoByDecl(decl);
		if (type != nullptr) {
			// An instance of a template the game asks for belongs to no module, it would be removed with the unused types
			type->AddRef();
			_cachedTypeInfos.emplace_back(String(declView), type);
		}
		return type;
	}

	void ScriptLoader::RunGarbageCollectionStep(std::int32_t tick)
	{
		if (tick == _gcTick) {
			return;
		}
		if (_gcTick == INT32_MIN) {
			// The steps collect the garbage from now on, not every call of the script
			_engine->SetEngineProperty(asEP_AUTO_GARBAGE_COLLECT, false);
		}
		_gcTick = tick;

		asUINT currentSize = 0, totalDestroyed = 0;
		_engine->GetGCStatistics(&currentSize, &totalDestroyed);
		// An object the collector got is either still there or destroyed by it, so the sum grows by the new ones
		asUINT seen = currentSize + totalDestroyed;
		asUINT added = seen - _gcObjectsSeen;
		_gcObjectsSeen = seen;
		if (currentSize > 0) {
			// A step for every new object as after a call before, and at least a part of all, so a cycle ends in a few seconds
			_engine->GarbageCollect(asGC_ONE_STEP | asGC_DESTROY_GARBAGE | asGC_DETECT_GARBAGE, std::max<asUINT>(added, currentSize / 64 + 1));
		}
	}

	void ScriptLoader::SetTimeLimit(std::uint32_t seconds)
	{
#if defined(WITH_THREADS)
		_watchdog->LimitPolls.store(seconds * 1000 / Watchdog::PollMs, std::memory_order_relaxed);
		if (!_watchdog->Worker) {
			ThreadOptions options;
			options.Name = "Script watchdog";
			_watchdog->Worker = Thread(options, [](void* arg) {
				static_cast<Watchdog*>(arg)->Run();
			}, _watchdog.get());
		}
#else
		static_cast<void>(seconds);
#endif
	}

	void ScriptLoader::StopScript()
	{
		_engine->SetEngineProperty(asEP_ABORT_EXECUTION, true);
	}

#if defined(WITH_THREADS)
	void ScriptLoader::ReportStopped(asIScriptContext* ctx)
	{
		_stopReported = true;

		asIScriptFunction* func = (ctx->GetState() == asEXECUTION_ABORTED ? ctx->GetFunction() : nullptr);
		if (func != nullptr) {
			const char* sectionName = nullptr;
			std::int32_t line = ctx->GetLineNumber(0, nullptr, &sectionName);
			LOGE("The script was stopped, it ran for too long in \"{}\" ({}:{})", func->GetDeclaration(),
				sectionName != nullptr ? sectionName : "", line);
		} else {
			LOGE("The script was stopped, it ran for too long");
		}
		OnScriptStopped();
	}
#endif

	String ScriptLoader::RealPath(StringView path)
	{
		String result = fs::GetAbsolutePath(path);
		if (result.empty()) {
			result = path;
		}
#if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		wchar_t widePath[MAX_PATH * 4];
		if (Utf8::ToUtf16(widePath, result.data()) > 0) {
			HANDLE handle = ::CreateFileW(widePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
				OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
			if (handle != INVALID_HANDLE_VALUE) {
				wchar_t finalPath[MAX_PATH * 4];
				DWORD length = ::GetFinalPathNameByHandleW(handle, finalPath, DWORD(arraySize(finalPath)), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
				::CloseHandle(handle);
				if (length > 0 && length < arraySize(finalPath)) {
					if (std::wcsncmp(finalPath, L"\\\\?\\UNC\\", 8) == 0) {
						finalPath[6] = L'\\';
						result = Utf8::FromUtf16(finalPath + 6);
					} else if (std::wcsncmp(finalPath, L"\\\\?\\", 4) == 0) {
						result = Utf8::FromUtf16(finalPath + 4);
					} else {
						result = Utf8::FromUtf16(finalPath);
					}
				}
			}
		}
#endif
		return result;
	}

	String ScriptLoader::NormalizePath(StringView path)
	{
		String result = RealPath(path);
		for (char& c : result) {
			if (c == '\\') {
				c = '/';
			}
#if defined(DEATH_TARGET_WINDOWS) || defined(DEATH_TARGET_APPLE)
			if (c >= 'A' && c <= 'Z') {
				c = char(c - 'A' + 'a');
			}
#endif
		}
		return result;
	}

	ScriptContextType ScriptLoader::Collect(StringView path, const HashMap<String, bool>& definedSymbols, ScriptBuildInput& input)
	{
		_includedFiles.clear();
		_foundDeclarations.clear();
		_collecting = &input;
		input.ContextType = AddScriptFromFile(path, definedSymbols);
		_collecting = nullptr;
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD)
		// A script that can't be read keeps the files it had watched, so it's read again once it's back
		if (input.ContextType != ScriptContextType::Unknown) {
			_collectedPath = path;
			_collectedSymbols = definedSymbols;
			_watchedFiles = Death::move(input.WatchedFiles);
#	if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
			// The files may be in other directories now
			CloseWatchNotifications();
			_watchNotificationsOpened = false;
#	endif
		}
#endif
		return input.ContextType;
	}

	ScriptContextType ScriptLoader::CollectAdditional(StringView path, const HashMap<String, bool>& definedSymbols, ScriptBuildInput& input)
	{
		_includedFiles.clear();
		_foundDeclarations.clear();
		_collecting = &input;
		input.ContextType = AddScriptFromFile(path, definedSymbols);
		_collecting = nullptr;
		_foundDeclarations.clear();
		return input.ContextType;
	}

	bool ScriptLoader::AddScriptSection(const char* name, StringView code)
	{
		if (_collecting == nullptr) {
			return false;
		}
		for (const ScriptBuildInput::Section& section : _collecting->Sections) {
			if (section.Name == name) {
				return false;
			}
		}
		_collecting->Sections.push_back({ name, String::nullTerminatedGlobalView(code) });
		return true;
	}

	ScriptContextType ScriptLoader::AddScriptFromFile(StringView path, const HashMap<String, bool>& definedSymbols)
	{
		String absolutePath = fs::GetAbsolutePath(path);
		if (absolutePath.empty()) {
			return ScriptContextType::Unknown;
		}

		// Include each file only once, also if its name is written in another case
		if (!_includedFiles.emplace(NormalizePath(absolutePath), true).second) {
			return ScriptContextType::AlreadyIncluded;
		}

		String scriptContent;
		if (!OnReadScript(absolutePath, scriptContent)) {
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD)
			// Taken before reading, so a change made while the file is read is seen again
			std::int64_t lastModified = fs::GetLastModificationTime(absolutePath).ToUnixMilliseconds();
#endif
			auto s = fs::Open(absolutePath, FileAccess::Read);
			if (s->GetSize() <= 0) {
				return ScriptContextType::Unknown;
			}

			scriptContent = String(NoInit, s->GetSize());
			s->Read(scriptContent.data(), s->GetSize());
			s->Dispose();
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD)
			String original = OnFindOriginalFile(absolutePath);
			std::int64_t originalLastModified = (!original.empty() ? fs::GetLastModificationTime(original).ToUnixMilliseconds() : 0);
			_collecting->WatchedFiles.push_back({ absolutePath, Death::move(original), lastModified, originalLastModified,
				lastModified, originalLastModified });
#endif
		} else if (scriptContent.empty()) {
			return ScriptContextType::Unknown;
		}

		ScriptContextType contextType = ScriptContextType::Legacy;
		SmallVector<String, 4> metadata;
		SmallVector<String, 0> includes;
		String currentClass, currentNamespace, metadataName, metadataDeclaration;
		std::int32_t scriptSize = (std::int32_t)scriptContent.size();

		// First perform the checks for #if directives to exclude code that shouldn't be compiled
		std::int32_t pos = 0;
		std::int32_t nested = 0;
		while (pos < scriptSize) {
			asUINT len = 0;
			asETokenClass t = ParseToken(scriptContent, pos, len);
			if (t == asTC_UNKNOWN && scriptContent[pos] == '#' && (pos + 1 < scriptSize)) {
				std::int32_t start = pos++;

				t = ParseToken(scriptContent, pos, len);

				StringView token = scriptContent.slice(pos, pos + len);
				pos += len;

				if (token == "if"_s) {
					t = ParseToken(scriptContent, pos, len);
					if (t == asTC_WHITESPACE) {
						pos += len;
						t = ParseToken(scriptContent, pos, len);
					}

					if (t == asTC_IDENTIFIER) {
						StringView word = scriptContent.slice(pos, pos + len);
						pos += len;

						auto it = definedSymbols.find(String::nullTerminatedView(word));
						bool defined = (it != definedSymbols.end() && it->second);

						for (std::int32_t i = start; i < pos; i++) {
							if (scriptContent[i] != '\n') {
								scriptContent[i] = ' ';
							}
						}

						if (defined) {
							nested++;
						} else {
							pos = ExcludeCode(scriptContent, pos);
						}
					}
				} else if (token == "endif"_s) {
					// Only remove the #endif if there was a matching #if
					if (nested > 0) {
						for (std::int32_t i = start; i < pos; i++) {
							if (scriptContent[i] != '\n') {
								scriptContent[i] = ' ';
							}
						}
						nested--;
					}
				}
			} else
				pos += len;
		}

		pos = 0;
		while (pos < scriptSize) {
			asUINT len = 0;
			asETokenClass t = ParseToken(scriptContent, pos, len);
			if (t == asTC_COMMENT || t == asTC_WHITESPACE) {
				pos += len;
				continue;
			}

			StringView token = scriptContent.slice(pos, pos + len);

			// Skip possible decorators before class and interface declarations
			if (token == "shared"_s || token == "abstract"_s || token == "mixin"_s || token == "external"_s) {
				pos += len;
				continue;
			}

			// Check if class or interface so the metadata for members can be gathered
			if (currentClass.empty() && (token == "class"_s || token == "interface"_s)) {
				do {
					pos += len;
					if (pos >= scriptSize) {
						t = asTC_UNKNOWN;
						break;
					}
					t = ParseToken(scriptContent, pos, len);
				} while (t == asTC_COMMENT || t == asTC_WHITESPACE);

				if (t == asTC_IDENTIFIER) {
					currentClass = scriptContent.slice(pos, pos + len);

					while (pos < scriptSize) {
						ParseToken(scriptContent, pos, len);

						if (scriptContent[pos] == '{') {
							pos += len;
							break;
						} else if (scriptContent[pos] == ';') {
							currentClass = "";
							pos += len;
							break;
						}

						pos += len;
					}
				}

				continue;
			}

			// Check if end of class
			if (!currentClass.empty() && token == "}"_s) {
				currentClass = { };
				pos += len;
				continue;
			}

			// Check if namespace so the metadata for members can be gathered
			if (token == "namespace"_s) {
				do {
					pos += len;
					t = ParseToken(scriptContent, pos, len);
				} while (t == asTC_COMMENT || t == asTC_WHITESPACE);

				// The compiler refuses much fewer nested ones
				if (currentNamespace.size() < MaxNamespaceLength) {
					if (!currentNamespace.empty()) {
						currentNamespace += "::"_s;
					}
					currentNamespace += scriptContent.slice(pos, pos + len);
				}

				// Search until first { is encountered
				while (pos < scriptSize) {
					ParseToken(scriptContent, pos, len);

					// If start of namespace section encountered stop
					if (scriptContent[pos] == '{') {
						pos += len;
						break;
					}

					pos += len;
				}

				continue;
			}

			// Check if end of namespace
			if (!currentNamespace.empty() && token == "}"_s) {
				StringView found = currentNamespace.findLast("::"_s);
				if (found != nullptr) {
					currentNamespace = currentNamespace.prefix(found.begin());
				} else {
					currentNamespace = { };
				}
				pos += len;
				continue;
			}

			if (token == "["_s) {
				pos = ExtractMetadata(scriptContent, pos, metadata);

				MetadataType type;
				ExtractDeclaration(scriptContent, pos, metadataName, metadataDeclaration, type);

				if (type != MetadataType::Unknown) {
					_foundDeclarations.emplace_back(Death::move(metadata), metadataName,
						metadataDeclaration, type, currentClass, currentNamespace);
				}
			} else if (token == "#"_s && (pos + 1 < scriptSize)) {
				std::int32_t start = pos++;

				t = ParseToken(scriptContent, pos, len);
				if (t == asTC_IDENTIFIER) {
					token = scriptContent.slice(pos, pos + len);
					if (token == "include"_s) {
						pos += len;
						t = ParseToken(scriptContent, pos, len);
						if (t == asTC_WHITESPACE) {
							pos += len;
							t = ParseToken(scriptContent, pos, len);
						}

						if (t == asTC_VALUE && len > 2 && (scriptContent[pos] == '"' || scriptContent[pos] == '\'')) {
							StringView filename = StringView(&scriptContent[pos + 1], len - 2);
							StringView invalidChar = filename.findAny("\n\r\t");
							if (invalidChar != nullptr) {
								String str = "Invalid file name for #include - it contains a line-break or tab: \""_s + filename.prefix(invalidChar.begin()) + "\""_s;
								_engine->WriteMessage(path.data(), 0, 0, asMSGTYPE_ERROR, str.data());
							} else {
								String filenameProcessed = OnProcessInclude(filename, absolutePath);
								if (!filenameProcessed.empty()) {
									includes.push_back(filenameProcessed);
								}
							}
							pos += len;

							for (std::int32_t i = start; i < pos; i++) {
								if (scriptContent[i] != '\n') {
									scriptContent[i] = ' ';
								}
							}
						}
					} else if (token == "pragma"_s) {
						pos += len;
						for (; pos < scriptSize && scriptContent[pos] != '\n'; pos++);

						OnProcessPragma(scriptContent.slice(start + 7, pos).trimmed(), contextType);

						for (std::int32_t i = start; i < pos; i++) {
							if (scriptContent[i] != '\n') {
								scriptContent[i] = ' ';
							}
						}
					}
				} else {
					// Check for lines starting with #!, e.g., shebang interpreter directive. These will be treated as comments and removed by the preprocessor
					if (scriptContent[pos] == '!') {
						pos += len;
						for (; pos < scriptSize && scriptContent[pos] != '\n'; pos++);

						for (std::int32_t i = start; i < pos; i++) {
							if (scriptContent[i] != '\n') {
								scriptContent[i] = ' ';
							}
						}
					}
				}
			} else {
				// Don't search for metadata/includes within statement blocks or between tokens in statements
				pos = SkipStatement(scriptContent, pos);
			}
		}

		// Append the actual script
		OnScriptSectionAdded(StringView(scriptContent.data(), scriptSize));
		_collecting->Sections.push_back({ path, Death::move(scriptContent) });

		if (includes.size() > 0) {
			if (_includeDepth >= MaxIncludeDepth) {
				LOGE("Too many nested includes in \"{}\"", path);
				return ScriptContextType::Unknown;
			}

			// Load all included scripts
			_includeDepth++;
			for (auto& include : includes) {
				// As in JJ2+, the script goes on without a file that isn't there
				if (fs::GetFileSize(include) <= 0) {
					String str = "Included file \""_s + fs::GetFileName(include) + "\" was not found"_s;
					_engine->WriteMessage(path.data(), 0, 0, asMSGTYPE_WARNING, str.data());
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD)
					// The script is read again once the file is there
					std::int64_t lastModified = fs::GetLastModificationTime(include).ToUnixMilliseconds();
					_collecting->WatchedFiles.push_back({ fs::GetAbsolutePath(include), {}, lastModified, 0, lastModified, 0 });
#endif
					continue;
				}
				if (AddScriptFromFile(include, definedSymbols) == ScriptContextType::Unknown) {
					_includeDepth--;
					return ScriptContextType::Unknown;
				}
			}
			_includeDepth--;
		}

		return contextType;
	}

	bool ScriptLoader::OnReadScript(StringView absolutePath, String& content)
	{
		return false;
	}

	ScriptBuildResult ScriptLoader::BuildInto(asIScriptModule* target, ScriptBuildInput& input)
	{
		OnAddGameSections(input);

#if defined(WITH_ANGELSCRIPT_BYTECODE_CACHE)
		// Only the module of a level, the compiler's messages are wanted while they're collected
		String cachePath = (target == _module && _messageSink == nullptr ? GetBytecodeCachePath(input) : String());
		if (!cachePath.empty() && LoadBytecode(cachePath)) {
			return ScriptBuildResult::Success;
		}
#endif
		for (const ScriptBuildInput::Section& section : input.Sections) {
			target->AddScriptSection(section.Name.data(), section.Code.data(), section.Code.size(), 0);
		}

		// A script of a hostile server could exhaust the stack or never finish
		constexpr std::uint64_t MaxBuildTimeMs = 120 * 1000;
		constexpr std::size_t MaxBuildStackSize = 1024 * 1024;
		std::size_t stackRemaining = 256 * 1024;
#if defined(WITH_THREADS)
		std::size_t stackSize;
		if (!Thread::GetCurrentStackInfo(stackSize, stackRemaining)) {
			stackRemaining = 256 * 1024;
		}
#elif defined(DEATH_TARGET_EMSCRIPTEN)
		stackRemaining = emscripten_stack_get_free();
#endif
		std::uint64_t endTime = Environment::QueryCoarseInterruptTimeAsMs() + MaxBuildTimeMs;
		asSetBuildLimits(_engine, asUINT(std::min(stackRemaining / 4 * 3, MaxBuildStackSize)), [](void* param) {
			return (Environment::QueryCoarseInterruptTimeAsMs() > *static_cast<std::uint64_t*>(param));
		}, &endTime);
		_messageCount = 0;
		_exceptionCounts.clear();
		std::int32_t r = target->Build();
		asSetBuildLimits(_engine, 0, nullptr, nullptr);
		if (r < 0) {
			return (ScriptBuildResult)r;
		}
#if defined(WITH_ANGELSCRIPT_BYTECODE_CACHE)
		if (!cachePath.empty()) {
			SaveBytecode(cachePath);
		}
#endif
		return ScriptBuildResult::Success;
	}

	// Another declaration of the same name replaces the metadata of the previous one
	static void StoreMetadata(HashMap<std::int32_t, Array<String>>& map, std::int32_t key, ArrayView<const String> metadata)
	{
		Array<String> copy(ValueInit, metadata.size());
		std::copy(metadata.begin(), metadata.end(), copy.begin());
		map[key] = Death::move(copy);
	}

	void ScriptLoader::UpdatePlayerMoves()
	{
		_playerMoves = PlayerMoveAnalyzer::Analyze(_engine, _module);
		for (asIScriptModule* module : _additionalModules) {
			PlayerMoves moves = PlayerMoveAnalyzer::Analyze(_engine, module);
			_playerMoves.AllFlags |= moves.AllFlags;
			_playerMoves.LocalState |= moves.LocalState;
			_playerMoves.HasUnknownInputs |= moves.HasUnknownInputs;
			if (!moves.IsEmpty()) {
				// Only the main module is repeated on the server, see PlayerScriptSandbox
				_playerMoves.CanBeRepeated = false;
				for (PlayerMoveSource& source : moves.Sources) {
					_playerMoves.Sources.push_back(Death::move(source));
				}
			}
		}
		_playerMovesRevision++;
	}

	asIScriptModule* ScriptLoader::BuildAdditional(const char* name, ScriptBuildInput& input)
	{
		asIScriptModule* module = _engine->GetModule(name, asGM_ALWAYS_CREATE);
		if (module == nullptr) {
			return nullptr;
		}
		if (BuildInto(module, input) != ScriptBuildResult::Success) {
			module->Discard();
			return nullptr;
		}
		_additionalModules.push_back(module);
		UpdatePlayerMoves();
		return module;
	}

	ScriptBuildResult ScriptLoader::Build(ScriptBuildInput& input)
	{
		ScriptBuildResult r = BuildInto(_module, input);
		if (r != ScriptBuildResult::Success) {
			return r;
		}

		UpdatePlayerMoves();

		// After the script has been built, the metadata strings should be stored for later lookup
		for (auto& decl : _foundDeclarations) {
			_module->SetDefaultNamespace(decl.Namespace.data());
			switch (decl.Type) {
				case MetadataType::Type: {
					std::int32_t typeId = _module->GetTypeIdByDecl(decl.Declaration.data());
					if (typeId >= 0) {
						StoreMetadata(_typeMetadataMap, typeId, decl.Metadata);
					}
					break;
				}
				case MetadataType::Function: {
					if (decl.ParentClass.empty()) {
						asIScriptFunction* func = _module->GetFunctionByDecl(decl.Declaration.data());
						if (func != nullptr) {
							StoreMetadata(_funcMetadataMap, func->GetId(), decl.Metadata);
						}
					} else {
						std::int32_t typeId = _module->GetTypeIdByDecl(decl.ParentClass.data());
						asITypeInfo* type = _engine->GetTypeInfoById(typeId);
						if (type == nullptr) {
							// Only classes that use a mixin class have a type
							break;
						}
						asIScriptFunction* func = type->GetMethodByDecl(decl.Declaration.data());
						if (func != nullptr) {
							auto it = _classMetadataMap.find(typeId);
							if (it == _classMetadataMap.end()) {
								it = _classMetadataMap.emplace(typeId, ClassMetadata()).first;
							}

							StoreMetadata(it->second.FuncMetadataMap, func->GetId(), decl.Metadata);
						}
					}
					break;
				}
				case MetadataType::VirtualProperty: {
					if (decl.ParentClass.empty()) {
						asIScriptFunction* func = _module->GetFunctionByName(String("get_"_s + decl.Declaration).data());
						if (func != nullptr) {
							StoreMetadata(_funcMetadataMap, func->GetId(), decl.Metadata);
						}
						func = _module->GetFunctionByName(String("set_"_s + decl.Declaration).data());
						if (func != nullptr) {
							StoreMetadata(_funcMetadataMap, func->GetId(), decl.Metadata);
						}
					} else {
						std::int32_t typeId = _module->GetTypeIdByDecl(decl.ParentClass.data());
						auto it = _classMetadataMap.find(typeId);
						if (it == _classMetadataMap.end()) {
							it = _classMetadataMap.emplace(typeId, ClassMetadata()).first;
						}

						asITypeInfo* type = _engine->GetTypeInfoById(typeId);
						if (type == nullptr) {
							// Only classes that use a mixin class have a type
							break;
						}
						asIScriptFunction* func = type->GetMethodByName(String("get_" + decl.Declaration).data());
						if (func != nullptr) {
							StoreMetadata(it->second.FuncMetadataMap, func->GetId(), decl.Metadata);
						}
						func = type->GetMethodByName(String("set_" + decl.Declaration).data());
						if (func != nullptr) {
							StoreMetadata(it->second.FuncMetadataMap, func->GetId(), decl.Metadata);
						}
					}
					break;
				}
				case MetadataType::Variable: {
					if (decl.ParentClass.empty()) {
						std::int32_t varIdx = _module->GetGlobalVarIndexByName(decl.Declaration.data());
						if (varIdx >= 0) {
							StoreMetadata(_varMetadataMap, varIdx, decl.Metadata);
						}
					} else {
						std::int32_t typeId = _module->GetTypeIdByDecl(decl.ParentClass.data());
						auto it = _classMetadataMap.find(typeId);
						if (it == _classMetadataMap.end()) {
							it = _classMetadataMap.emplace(typeId, ClassMetadata()).first;
						}

						asITypeInfo* objectType = _engine->GetTypeInfoById(typeId);
						if (objectType == nullptr) {
							// Only classes that use a mixin class have a type
							break;
						}
						std::int32_t idx = -1;
						for (std::uint32_t i = 0; i < (std::uint32_t)objectType->GetPropertyCount(); i++) {
							const char* name;
							objectType->GetProperty(i, &name);
							if (decl.Declaration == StringView(name)) {
								idx = i;
								break;
							}
						}

						if (idx >= 0) {
							StoreMetadata(it->second.VarMetadataMap, idx, decl.Metadata);
						}
					}
					break;
				}
				case MetadataType::FunctionOrVariable: {
					if (decl.ParentClass .empty()) {
						std::int32_t varIdx = _module->GetGlobalVarIndexByName(decl.Name.data());
						if (varIdx >= 0) {
							StoreMetadata(_varMetadataMap, varIdx, decl.Metadata);
						} else {
							asIScriptFunction* func = _module->GetFunctionByDecl(decl.Declaration.data());
							if (func != nullptr) {
								StoreMetadata(_funcMetadataMap, func->GetId(), decl.Metadata);
							}
						}
					} else {
						std::int32_t typeId = _module->GetTypeIdByDecl(decl.ParentClass.data());
						auto it = _classMetadataMap.find(typeId);
						if (it == _classMetadataMap.end()) {
							it = _classMetadataMap.emplace(typeId, ClassMetadata()).first;
						}

						asITypeInfo* objectType = _engine->GetTypeInfoById(typeId);
						if (objectType == nullptr) {
							// Only classes that use a mixin class have a type
							break;
						}
						std::int32_t idx = -1;
						for (std::uint32_t i = 0; i < (std::uint32_t)objectType->GetPropertyCount(); i++) {
							const char* name;
							objectType->GetProperty(i, &name);
							if (decl.Name == StringView(name)) {
								idx = i;
								break;
							}
						}

						if (idx >= 0) {
							StoreMetadata(it->second.VarMetadataMap, idx, decl.Metadata);
						} else {
							asIScriptFunction* func = objectType->GetMethodByDecl(decl.Declaration.data());
							if (func != nullptr) {
								StoreMetadata(it->second.FuncMetadataMap, func->GetId(), decl.Metadata);
							}
						}
					}
					break;
				}
			}
		}
		_module->SetDefaultNamespace("");

		// _foundDeclarations is not needed anymore
		_foundDeclarations.clear();

		return ScriptBuildResult::Success;
	}

	void ScriptLoader::SetContextType(ScriptContextType value)
	{
		_scriptContextType = value;
	}

	void ScriptLoader::SetMessageSink(SmallVectorImpl<ScriptMessage>* sink)
	{
		_messageSink = sink;
	}

	Array<std::uint8_t> ScriptLoader::SaveMainModule() const
	{
		class WriteStream : public asIBinaryStream
		{
		public:
			Array<std::uint8_t> Data;

			int Read(void* ptr, asUINT size) override {
				return -1;
			}

			int Write(const void* ptr, asUINT size) override {
				arrayAppend(Data, arrayView(static_cast<const std::uint8_t*>(ptr), size));
				return 0;
			}
		};

		WriteStream stream;
		if (_module == nullptr || _module->SaveByteCode(&stream, false) < 0) {
			return {};
		}
		return Death::move(stream.Data);
	}

#if defined(WITH_ANGELSCRIPT_BYTECODE_CACHE)
	namespace
	{
		// FNV-1a, enough to tell the scripts and the configurations of the engine apart
		class BytecodeHash
		{
		public:
			BytecodeHash()
				: _value(14695981039346656037ull) {}

			void Add(const void* data, std::size_t size) {
				const std::uint8_t* bytes = static_cast<const std::uint8_t*>(data);
				for (std::size_t i = 0; i < size; i++) {
					_value ^= bytes[i];
					_value *= 1099511628211ull;
				}
			}

			void AddText(StringView text) {
				Add(text.data(), text.size());
				Add("", 1);
			}

			void AddNumber(std::int64_t value) {
				Add(&value, sizeof(value));
			}

			std::uint64_t GetValue() const {
				return _value;
			}

		private:
			std::uint64_t _value;
		};

		class BytecodeStream : public asIBinaryStream
		{
		public:
			explicit BytecodeStream(Stream* stream)
				: _stream(stream) {}

			int Read(void* ptr, asUINT size) override {
				return (_stream->Read(ptr, size) == std::int64_t(size) ? 0 : -1);
			}

			int Write(const void* ptr, asUINT size) override {
				return (_stream->Write(ptr, size) == std::int64_t(size) ? 0 : -1);
			}

		private:
			Stream* _stream;
		};

		// Bytecode refers to what the application registered by index, the cache is valid only for the same configuration
		void AddEngineConfiguration(BytecodeHash& hash, asIScriptEngine* engine)
		{
			for (asUINT i = 0; i < engine->GetObjectTypeCount(); i++) {
				asITypeInfo* type = engine->GetObjectTypeByIndex(i);
				hash.AddText(type->GetName());
				hash.AddText(type->GetNamespace() != nullptr ? type->GetNamespace() : "");
				hash.AddNumber(std::int64_t(type->GetFlags()));
				hash.AddNumber(type->GetSize());
				for (asUINT j = 0; j < type->GetPropertyCount(); j++) {
					std::int32_t offset = 0;
					type->GetProperty(j, nullptr, nullptr, nullptr, nullptr, &offset);
					hash.AddText(type->GetPropertyDeclaration(j, true));
					hash.AddNumber(offset);
				}
				for (asUINT j = 0; j < type->GetBehaviourCount(); j++) {
					asEBehaviours behaviour;
					asIScriptFunction* func = type->GetBehaviourByIndex(j, &behaviour);
					hash.AddNumber(behaviour);
					hash.AddText(func->GetDeclaration(true, true, false));
				}
				for (asUINT j = 0; j < type->GetFactoryCount(); j++) {
					hash.AddText(type->GetFactoryByIndex(j)->GetDeclaration(true, true, false));
				}
				for (asUINT j = 0; j < type->GetMethodCount(); j++) {
					hash.AddText(type->GetMethodByIndex(j)->GetDeclaration(true, true, false));
				}
			}
			for (asUINT i = 0; i < engine->GetGlobalFunctionCount(); i++) {
				hash.AddText(engine->GetGlobalFunctionByIndex(i)->GetDeclaration(true, true, false));
			}
			for (asUINT i = 0; i < engine->GetGlobalPropertyCount(); i++) {
				const char* name = nullptr;
				const char* nameSpace = nullptr;
				int typeId = 0;
				bool isConst = false;
				engine->GetGlobalPropertyByIndex(i, &name, &nameSpace, &typeId, &isConst);
				hash.AddText(name);
				hash.AddText(nameSpace != nullptr ? nameSpace : "");
				hash.AddText(engine->GetTypeDeclaration(typeId, true));
				hash.AddNumber(isConst ? 1 : 0);
			}
			for (asUINT i = 0; i < engine->GetEnumCount(); i++) {
				asITypeInfo* type = engine->GetEnumByIndex(i);
				hash.AddText(type->GetName());
				for (asUINT j = 0; j < type->GetEnumValueCount(); j++) {
					asINT64 value = 0;
					hash.AddText(type->GetEnumValueByIndex(j, &value));
					hash.AddNumber(value);
				}
			}
			for (asUINT i = 0; i < engine->GetFuncdefCount(); i++) {
				hash.AddText(engine->GetFuncdefByIndex(i)->GetFuncdefSignature()->GetDeclaration(true, true, false));
			}
			for (asUINT i = 0; i < engine->GetTypedefCount(); i++) {
				asITypeInfo* type = engine->GetTypedefByIndex(i);
				hash.AddText(type->GetName());
				hash.AddNumber(type->GetUnderlyingTypeId());
			}
		}
	}

	String ScriptLoader::GetBytecodeCachePath(const ScriptBuildInput& input) const
	{
		if (input.Sections.empty()) {
			return {};
		}

		BytecodeHash hash;
		// The format of the fork, changed when it saves something new
		hash.AddText(ANGELSCRIPT_VERSION_STRING "/" ANGELSCRIPT_UPSTREAM_COMMIT "/Jazz2-1"_s);
		hash.AddNumber(sizeof(void*));
		for (std::int32_t prop = 1; prop < asEP_LAST_PROPERTY; prop++) {
			hash.AddNumber(std::int64_t(_engine->GetEngineProperty(asEEngineProp(prop))));
		}
		AddEngineConfiguration(hash, _engine);
		for (const ScriptBuildInput::Section& section : input.Sections) {
			hash.AddText(section.Name);
			hash.AddText(section.Code);
		}

		char fileName[21];
		std::uint64_t value = hash.GetValue();
		for (std::int32_t i = 15; i >= 0; i--) {
			fileName[i] = "0123456789abcdef"[value & 0xF];
			value >>= 4;
		}
		std::memcpy(&fileName[16], ".asb", 4);
		return fs::CombinePath({ ContentResolver::Get().GetCachePath(), "Scripts"_s, StringView(fileName, 20) });
	}

	bool ScriptLoader::LoadBytecode(StringView path)
	{
		if (!fs::IsReadableFile(path)) {
			return false;
		}
		auto s = fs::Open(path, FileAccess::Read);
		if (!s->IsValid()) {
			return false;
		}
		BytecodeStream stream(s.get());
		if (_module->LoadByteCode(&stream) < 0) {
			LOGW("Cannot load cached script \"{}\", it will be compiled", path);
			return false;
		}
		LOGD("Script loaded from cache \"{}\"", path);
		return true;
	}

	void ScriptLoader::SaveBytecode(StringView path)
	{
		fs::CreateDirectories(fs::GetDirectoryName(path));
		auto s = fs::Open(path, FileAccess::Write);
		if (!s->IsValid()) {
			return;
		}
		BytecodeStream stream(s.get());
		// With the debug information, so the errors of the script have their lines
		if (_module->SaveByteCode(&stream, false) < 0) {
			s->Dispose();
			fs::RemoveFile(path);
		}
	}
#endif

#if defined(WITH_ANGELSCRIPT_HOT_RELOAD)
	String ScriptLoader::OnFindOriginalFile(StringView absolutePath)
	{
		return {};
	}

#	if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
	void ScriptLoader::CloseWatchNotifications()
	{
		for (void* handle : _watchNotifications) {
			::FindCloseChangeNotification(handle);
		}
		_watchNotifications.clear();
	}
#	endif

	bool ScriptLoader::HaveScriptFilesChanged()
	{
#if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		// The directories of the files tell when anything in them changed, the files aren't looked at on the main thread until then
		if (!_watchNotificationsOpened) {
			_watchNotificationsOpened = true;
			// Also what changed before they were opened
			_watchCheckPending = true;
			SmallVector<String, 2> directories;
			for (const ScriptBuildInput::WatchedFile& file : _watchedFiles) {
				for (StringView path : { StringView(file.Path), StringView(file.Original) }) {
					if (path.empty()) {
						continue;
					}
					String directory(fs::GetDirectoryName(path));
					if (!directory.empty() && std::find(directories.begin(), directories.end(), directory) == directories.end()) {
						directories.push_back(Death::move(directory));
					}
				}
			}
			for (const String& directory : directories) {
				wchar_t wideDirectory[MAX_PATH * 4];
				HANDLE handle = (Utf8::ToUtf16(wideDirectory, directory.data()) > 0
					? ::FindFirstChangeNotificationW(wideDirectory, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE)
					: INVALID_HANDLE_VALUE);
				if (handle == INVALID_HANDLE_VALUE) {
					// The files are looked at in every check then
					CloseWatchNotifications();
					break;
				}
				_watchNotifications.push_back(handle);
			}
		}
		if (!_watchNotifications.empty()) {
			bool notified = false;
			for (void* handle : _watchNotifications) {
				if (::WaitForSingleObject(handle, 0) == WAIT_OBJECT_0) {
					// Before the files are looked at, so a change made meanwhile is seen in the next check
					::FindNextChangeNotification(handle);
					notified = true;
				}
			}
			if (!notified && !_watchCheckPending) {
				return false;
			}
		}
#endif
		bool changed = false, settled = true;
		for (ScriptBuildInput::WatchedFile& file : _watchedFiles) {
			std::int64_t lastModified = fs::GetLastModificationTime(file.Path).ToUnixMilliseconds();
			std::int64_t originalLastModified = (!file.Original.empty() ? fs::GetLastModificationTime(file.Original).ToUnixMilliseconds() : 0);
			changed |= (lastModified != file.LastModified || originalLastModified != file.OriginalLastModified);
			settled &= (lastModified == file.PolledLastModified && originalLastModified == file.PolledOriginalLastModified);
			file.PolledLastModified = lastModified;
			file.PolledOriginalLastModified = originalLastModified;
		}
#if defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)
		_watchCheckPending = (changed && !settled);
#endif
		if (!changed || !settled) {
			return false;
		}
		for (const ScriptBuildInput::WatchedFile& file : _watchedFiles) {
			// The copy follows its original, also the next load of the level runs the changed script then
			if (!file.Original.empty() && file.PolledOriginalLastModified != file.OriginalLastModified) {
				fs::Copy(file.Original, file.Path);
			}
		}
		return true;
	}

	HotReloadResult ScriptLoader::HotReload(SmallVectorImpl<ScriptMessage>& messages, std::uint32_t& changedCount, std::uint32_t& addedCount)
	{
		changedCount = 0;
		addedCount = 0;

		SmallVectorImpl<ScriptMessage>* previousSink = _messageSink;
		_messageSink = &messages;

		// Collect() replaces what it was collected from
		String path = _collectedPath;
		HashMap<String, bool> definedSymbols = _collectedSymbols;
		ScriptBuildInput input;
		ScriptContextType contextType = Collect(path, definedSymbols, input);
		// The metadata stays as it was loaded, the functions keep their identity
		_foundDeclarations.clear();

		HotReloadResult result;
		if (contextType == ScriptContextType::Unknown) {
			// The same files stay watched, the error is reported again only once one of them changes
			for (ScriptBuildInput::WatchedFile& file : _watchedFiles) {
				file.LastModified = fs::GetLastModificationTime(file.Path).ToUnixMilliseconds();
				file.PolledLastModified = file.LastModified;
				file.OriginalLastModified = file.PolledOriginalLastModified;
			}
			messages.push_back({ path, 0, 0, asMSGTYPE_ERROR, "Cannot read the script"_s });
			result = HotReloadResult::BuildFailed;
		} else if (contextType != _scriptContextType) {
			messages.push_back({ path, 0, 0, asMSGTYPE_ERROR, "The context of the script changed"_s });
			result = HotReloadResult::NotSupported;
		} else {
			// The global variables keep the values of the running module, the new ones are initialized when they're added
			asIScriptModule* rebuilt = _engine->GetModule("HotReload", asGM_ALWAYS_CREATE);
			asPWORD initGlobalVars = _engine->GetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD);
			_engine->SetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD, false);
			ScriptBuildResult r = BuildInto(rebuilt, input);
			_engine->SetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD, initGlobalVars);

			if (r != ScriptBuildResult::Success) {
				result = HotReloadResult::BuildFailed;
			} else {
				asUINT changed = 0, added = 0;
				result = (asHotSwapModule(_module, rebuilt, &changed, &added) >= 0 ? HotReloadResult::Reloaded : HotReloadResult::NotSupported);
				changedCount = changed;
				addedCount = added;
#if defined(WITH_THREADS)
				if (result == HotReloadResult::Reloaded && _timeLimitExceeded.load(std::memory_order_relaxed)) {
					// The endless loop may be fixed now
					_timeLimitExceeded.store(false, std::memory_order_relaxed);
					_stopReported = false;
					_engine->SetEngineProperty(asEP_ABORT_EXECUTION, false);
				}
#endif
			}
			rebuilt->Discard();
			UpdatePlayerMoves();
			// What the module had is freed, the automatic collection did it in Discard()
			_engine->GarbageCollect();
		}

		_messageSink = previousSink;
		return result;
	}
#endif

	asETokenClass ScriptLoader::ParseToken(StringView scriptContent, std::int32_t pos, asUINT& len) const
	{
		if (pos >= std::int32_t(scriptContent.size())) {
			// The engine would return one more character
			len = 0;
			return asTC_UNKNOWN;
		}
		return _engine->ParseToken(&scriptContent[pos], scriptContent.size() - pos, &len);
	}

	std::int32_t ScriptLoader::ExcludeCode(String& scriptContent, std::int32_t pos)
	{
		std::int32_t scriptSize = (std::int32_t)scriptContent.size();
		asUINT len = 0;
		std::int32_t nested = 0;

		while (pos < scriptSize) {
			ParseToken(scriptContent, pos, len);
			if (scriptContent[pos] == '#') {
				scriptContent[pos] = ' ';
				pos++;

				ParseToken(scriptContent, pos, len);

				StringView token = scriptContent.slice(pos, pos + len);

				if (token == "if"_s) {
					nested++;
				} else if (token == "endif"_s) {
					if (nested-- == 0) {
						for (std::uint32_t i = pos; i < pos + len; i++) {
							if (scriptContent[i] != '\n') {
								scriptContent[i] = ' ';
							}
						}

						pos += len;
						break;
					}
				}
			}
			if (scriptContent[pos] != '\n') {
				for (std::uint32_t i = pos; i < pos + len; i++) {
					if (scriptContent[i] != '\n') {
						scriptContent[i] = ' ';
					}
				}
			}
			pos += len;
		}

		return pos;
	}

	std::int32_t ScriptLoader::SkipStatement(String& scriptContent, std::int32_t pos)
	{
		std::int32_t scriptSize = (std::int32_t)scriptContent.size();
		asUINT len = 0;

		// Skip until ; or { whichever comes first
		char prevSignificant = '\0';
		while (pos < scriptSize && scriptContent[pos] != ';' && scriptContent[pos] != '{') {
			asETokenClass t = ParseToken(scriptContent, pos, len);
			if (t == asTC_IDENTIFIER && prevSignificant != '@' && prevSignificant != '.') {
				// Scripts of JJ2+ declare value conversions as `jjPALCOLOR opImplCast()`, which AngelScript means for handles
				// only - its compiler asserts on such a method (JJ2+ has the asserts compiled out), the conversion is the same
				MutableStringView identifier(&scriptContent[pos], len);
				if (identifier == "opImplCast"_s) {
					std::memcpy(&scriptContent[pos], "opImplConv", len);
				} else if (identifier == "opCast"_s) {
					std::memcpy(&scriptContent[pos], "opConv", len);
				}
			}
			if (t != asTC_COMMENT && t != asTC_WHITESPACE) {
				prevSignificant = scriptContent[pos + len - 1];
			}
			pos += len;
		}

		// Skip entire statement block
		if (pos < scriptSize && scriptContent[pos] == '{') {
			pos += 1;

			// Returns the position of the next token that isn't a whitespace or a comment, and its class and length
			auto nextToken = [this, &scriptContent, scriptSize](std::int32_t from, asETokenClass& tokenClass, asUINT& tokenLength) {
				tokenClass = asTC_UNKNOWN;
				tokenLength = 0;
				while (from < scriptSize) {
					tokenClass = _engine->ParseToken(&scriptContent[from], scriptSize - from, &tokenLength);
					if (tokenClass != asTC_COMMENT && tokenClass != asTC_WHITESPACE) {
						break;
					}
					from += tokenLength;
				}
				return from;
			};

			std::int32_t level = 1;
			while (level > 0 && pos < scriptSize) {
				asETokenClass t = ParseToken(scriptContent, pos, len);
				if (t == asTC_KEYWORD) {
					if (scriptContent[pos] == '{') {
						level++;
					} else if (scriptContent[pos] == '}') {
						level--;
					} else if (MutableStringView(&scriptContent[pos], len) == "const"_s) {
						// AngelScript before 2.35.0 gave `const auto@ x = y` the type of `y` as it is, a handle to a mutable
						// object if `y` is one, and scripts of JJ2+ of that time call methods that change the object through
						// such a handle - without the `const` it's still a handle to a const object if `y` is one
						asETokenClass t2, t3;
						asUINT len2, len3;
						std::int32_t pos2 = nextToken(pos + len, t2, len2);
						if (t2 == asTC_KEYWORD && MutableStringView(&scriptContent[pos2], len2) == "auto"_s) {
							std::int32_t pos3 = nextToken(pos2 + len2, t3, len3);
							if (t3 == asTC_KEYWORD && scriptContent[pos3] == '@') {
								std::memset(&scriptContent[pos], ' ', len);
							}
						}
					}
				}

				pos += len;
			}
		} else {
			pos += 1;
		}
		return pos;
	}

	std::int32_t ScriptLoader::ExtractMetadata(MutableStringView scriptContent, std::int32_t pos, SmallVectorImpl<String>& metadata)
	{
		std::int32_t scriptSize = (std::int32_t)scriptContent.size();

		metadata.clear();

		// Extract all metadata, they can be separated by whitespace and comments
		while (true) {
			Array<char> metadataString;

			// Overwrite the metadata with space characters to allow compilation
			scriptContent[pos++] = ' ';

			std::int32_t level = 1;
			asUINT len = 0;
			while (level > 0 && pos < scriptSize) {
				asETokenClass t = ParseToken(scriptContent, pos, len);
				if (t == asTC_KEYWORD) {
					if (scriptContent[pos] == '[') {
						level++;
					} else if (scriptContent[pos] == ']') {
						level--;
					}
				}

				// Copy the metadata to our buffer
				if (level > 0) {
					arrayAppend(metadataString, arrayView((const char*)&scriptContent[pos], len));
				}

				if (t != asTC_WHITESPACE) {
					for (uint32_t i = pos; i < pos + len; i++) {
						if (scriptContent[i] != '\n') {
							scriptContent[i] = ' ';
						}
					}
				}

				pos += len;
			}

			metadata.emplace_back(metadataString.data(), metadataString.size());

			// Check for more metadata, possibly separated by comments
			asETokenClass t = ParseToken(scriptContent, pos, len);
			while (t == asTC_COMMENT || t == asTC_WHITESPACE) {
				pos += len;
				t = ParseToken(scriptContent, pos, len);
			}

			if (scriptContent[pos] != '[') {
				break;
			}
		}

		return pos;
	}

	std::int32_t ScriptLoader::ExtractDeclaration(StringView scriptContent, std::int32_t pos, String& name, String& declaration, MetadataType& type)
	{
		std::int32_t scriptSize = (std::int32_t)scriptContent.size();
		std::int32_t start = pos;

		declaration = {};
		type = MetadataType::Unknown;

		StringView token;
		asUINT len = 0;
		asETokenClass t = asTC_WHITESPACE;

		// Skip white spaces, comments and leading decorators
		do {
			pos += len;
			t = ParseToken(scriptContent, pos, len);
			token = scriptContent.sliceSize(pos, len);
		} while (t == asTC_WHITESPACE || t == asTC_COMMENT ||
				  token == "private"_s || token == "protected"_s || token == "shared"_s ||
				  token == "external"_s || token == "final"_s || token == "abstract"_s);

		// We're expecting, either a class, interface, function, or variable declaration
		if (t == asTC_KEYWORD || t == asTC_IDENTIFIER) {
			token = scriptContent.sliceSize(pos, len);
			if (token == "interface"_s || token == "class"_s || token == "enum"_s) {
				do {
					pos += len;
					t = ParseToken(scriptContent, pos, len);
				} while (t == asTC_WHITESPACE || t == asTC_COMMENT);

				if (t == asTC_IDENTIFIER) {
					type = MetadataType::Type;
					declaration = scriptContent.slice(pos, pos + len);
					pos += len;
					return pos;
				}
			} else {
				// For function declarations, store everything up to the start of the 
				// statement block, except for succeeding decorators (final, override, etc)
				// For variable declaration store just the name as there can only be one

				// We'll only know if the declaration is a variable or function declaration
				// when we see the statement block, or absense of a statement block.
				bool hasParenthesis = false;
				std::int32_t nestedParenthesis = 0;
				declaration += scriptContent.slice(pos, pos + len);
				pos += len;
				for (; pos < scriptSize && declaration.size() < MaxDeclarationLength;) {
					t = ParseToken(scriptContent, pos, len);
					token = scriptContent.sliceSize(pos, len);
					if (t == asTC_KEYWORD) {
						if (token == "{"_s && nestedParenthesis == 0) {
							if (hasParenthesis) {
								type = MetadataType::Function;
							} else {
								declaration = name;
								type = MetadataType::VirtualProperty;
							}
							return pos;
						}
						if ((token == "="_s && !hasParenthesis) || token == ";"_s) {
							if (hasParenthesis) {
								// The declaration is ambigous, it can be variable with initialization, or function prototype
								type = MetadataType::FunctionOrVariable;
							} else {
								declaration = name;
								type = MetadataType::Variable;
							}
							return pos;
						} else if (token == "("_s) {
							nestedParenthesis++;

							// This is the first parenthesis we encounter. If the parenthesis isn't followed
							// by a statement block, then this is a variable declaration, in which case we
							// should only store the type and name of the variable, not the initialization parameters.
							hasParenthesis = true;
						} else if (token == ")"_s) {
							nestedParenthesis--;
						}
					} else if (t == asTC_IDENTIFIER && nestedParenthesis == 0) {
						name = token;
					}

					if (!hasParenthesis || nestedParenthesis > 0 || t != asTC_IDENTIFIER || (token != "final"_s && token != "override"_s)) {
						declaration += token;
					}
					pos += len;
				}
			}
		}

		return start;
	}

	ArrayView<String> ScriptLoader::GetMetadataForType(std::int32_t typeId)
	{
		auto it = _typeMetadataMap.find(typeId);
		if (it != _typeMetadataMap.end()) {
			return it->second;
		}
		return {};
	}

	ArrayView<String> ScriptLoader::GetMetadataForFunction(asIScriptFunction* func)
	{
		if (func != nullptr) {
			auto it = _funcMetadataMap.find(func->GetId());
			if (it != _funcMetadataMap.end()) {
				return it->second;
			}
		}
		return {};
	}

	ArrayView<String> ScriptLoader::GetMetadataForVariable(std::int32_t varIdx)
	{
		auto it = _varMetadataMap.find(varIdx);
		if (it != _varMetadataMap.end()) {
			return it->second;
		}
		return {};
	}

	ArrayView<String> ScriptLoader::GetMetadataForTypeProperty(std::int32_t typeId, std::int32_t varIdx)
	{
		auto typeIt = _classMetadataMap.find(typeId);
		if (typeIt == _classMetadataMap.end()) {
			return {};
		}
		auto propIt = typeIt->second.VarMetadataMap.find(varIdx);
		if (propIt == typeIt->second.VarMetadataMap.end()) {
			return {};
		}
		return propIt->second;
	}

	ArrayView<String> ScriptLoader::GetMetadataForTypeMethod(std::int32_t typeId, asIScriptFunction* method)
	{
		if (method == nullptr) {
			return {};
		}
		auto typeIt = _classMetadataMap.find(typeId);
		if (typeIt == _classMetadataMap.end()) {
			return {};
		}
		auto methodIt = typeIt->second.FuncMetadataMap.find(method->GetId());
		if (methodIt == typeIt->second.FuncMetadataMap.end()) {
			return {};
		}
		return methodIt->second;
	}

	String ScriptLoader::MakeRelativePath(StringView path, StringView relativeToFile)
	{
		if (path.empty() || path.size() > fs::MaxPathLength) return {};

		char result[fs::MaxPathLength + 1];
		std::size_t length = 0;

		if (path[0] == '/' || path[0] == '\\') {
			// Absolute path from "Content" directory
			const char* src = &path[1];
			const char* srcLast = src;

			auto contentPath = ContentResolver::Get().GetContentPath();
			std::memcpy(result, contentPath.data(), contentPath.size());
			char* dst = result + contentPath.size();
			if (*(dst - 1) == '/' || *(dst - 1) == '\\') {
				dst--;
			}
			char* dstStart = dst;
			char* dstLast = dstStart;

			while (true) {
				bool end = (src - path.begin()) >= path.size();
				if (end || *src == '/' || *src == '\\') {
					if (src > srcLast) {
						size_t length = src - srcLast;
						if (length == 1 && srcLast[0] == '.') {
							// Ignore this
						} else if (length == 2 && srcLast[0] == '.' && srcLast[1] == '.') {
							if (dst != dstStart) {
								if (dst == dstLast && dstStart <= dstLast - 1) {
									dstLast--;
									while (dstStart <= dstLast) {
										if (*dstLast == '/' || *dstLast == '\\') {
											break;
										}
										dstLast--;
									}
								}
								dst = dstLast;
							}
						} else {
							dstLast = dst;

							if ((dst - result) + (sizeof(fs::PathSeparator) - 1) + (src - srcLast) >= fs::MaxPathLength) {
								return {};
							}

							if (dst != result) {
								std::memcpy(dst, fs::PathSeparator, sizeof(fs::PathSeparator) - 1);
								dst += sizeof(fs::PathSeparator) - 1;
							}
							std::memcpy(dst, srcLast, src - srcLast);
							dst += src - srcLast;
						}
					}
					if (end) {
						break;
					}
					srcLast = src + 1;
				}
				src++;
			}
			length = dst - result;
		} else {
			// Relative path to script file
			String dirPath = fs::GetDirectoryName(relativeToFile);
			if (dirPath.empty()) return {};

			const char* src = &path[0];
			const char* srcLast = src;

			std::memcpy(result, dirPath.data(), dirPath.size());
			char* dst = result + dirPath.size();
			if (*(dst - 1) == '/' || *(dst - 1) == '\\') {
				dst--;
			}
			char* searchBack = dst - 2;

			char* dstStart = dst;
			while (result <= searchBack) {
				if (*searchBack == '/' || *searchBack == '\\') {
					dstStart = searchBack + 1;
					break;
				}
				searchBack--;
			}
			char* dstLast = dstStart;

			while (true) {
				bool end = (src - path.begin()) >= path.size();
				if (end || *src == '/' || *src == '\\') {
					if (src > srcLast) {
						size_t length = src - srcLast;
						if (length == 1 && srcLast[0] == '.') {
							// Ignore this
						} else if (length == 2 && srcLast[0] == '.' && srcLast[1] == '.') {
							if (dst != dstStart) {
								if (dst == dstLast && dstStart <= dstLast - 1) {
									dstLast--;
									while (dstStart <= dstLast) {
										if (*dstLast == '/' || *dstLast == '\\') {
											break;
										}
										dstLast--;
									}
								}
								dst = dstLast;
							}
						} else {
							dstLast = dst;

							if ((dst - result) + (sizeof(fs::PathSeparator) - 1) + (src - srcLast) >= fs::MaxPathLength) {
								return {};
							}

							if (dst != result) {
								std::memcpy(dst, fs::PathSeparator, sizeof(fs::PathSeparator) - 1);
								dst += sizeof(fs::PathSeparator) - 1;
							}
							std::memcpy(dst, srcLast, src - srcLast);
							dst += src - srcLast;
						}
					}
					if (end) {
						break;
					}
					srcLast = src + 1;
				}
				src++;
			}
			length = dst - result;
		}

		return String(result, length);
	}

	asIScriptContext* ScriptLoader::RequestContextCallback(asIScriptEngine* engine, void* param)
	{
		auto _this = static_cast<ScriptLoader*>(param);
		if (FrameStatistics::IsEnabled() && _this->_timedContextDepth++ == 0) {
			_this->_timedContextStart = TimeStamp::Now();
		}

		// Check if there is a free context available in the pool
		asIScriptContext* ctx;
		if (!_this->_contextPool.empty()) {
			ctx = _this->_contextPool.pop_back_val();
		} else {
			ctx = engine->CreateContext();
#if defined(WITH_THREADS)
			std::unique_lock lock(_this->_watchdog->ContextsLock);
			_this->_watchdog->Contexts.push_back(ctx);
#endif
		}
#if defined(WITH_THREADS)
		if (_this->_contextDepth++ == 0) {
			_this->_callSerial.store(_this->_callSerial.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
		}
#endif
#if defined(WITH_ANGELSCRIPT_DEBUGGER)
		ScriptDebugger::OnContextRequested(ctx);
#endif
		_this->OnContextRequested(ctx);
		return ctx;
	}

	void ScriptLoader::ReturnContextCallback(asIScriptEngine* engine, asIScriptContext* ctx, void* param)
	{
		auto _this = static_cast<ScriptLoader*>(param);
#if defined(WITH_THREADS)
		if DEATH_UNLIKELY(_this->_timeLimitExceeded.load(std::memory_order_relaxed)) {
			// The script may see the request of the other thread half done and end only suspended
			if (ctx->GetState() == asEXECUTION_SUSPENDED) {
				ctx->Abort();
			}
			if (!_this->_stopReported && (_this->_contextDepth == 1 || ctx->GetState() == asEXECUTION_ABORTED)) {
				_this->ReportStopped(ctx);
			}
		}
#endif

		// Unprepare the context to free any objects it may still hold (e.g., return value)
		// This must be done before making the context available for re-use, as the clean
		// up may trigger other script executions, e.g., if a destructor needs to call a function.
		ctx->Unprepare();
#if defined(WITH_ANGELSCRIPT_DEBUGGER)
		ScriptDebugger::OnContextReturned(ctx);
#endif
		_this->OnContextReturned(ctx);

		// Place the context into the pool for when it will be needed again
		_this->_contextPool.push_back(ctx);
		ScriptMemoryScope::OnScriptReturned();
#if defined(WITH_THREADS)
		if (--_this->_contextDepth == 0) {
			_this->_callSerial.store(_this->_callSerial.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
		}
#endif

		// Calls within one frame add up into the same counter
		if (_this->_timedContextDepth > 0 && --_this->_timedContextDepth == 0) {
			FrameStatistics::AddCounter("Script logic", _this->_timedContextStart.GetMillisecondsSince(), FrameStatistics::Unit::Milliseconds);
			FrameStatistics::AddCounter("Script calls", 1.0f, FrameStatistics::Unit::Number);
		}
	}

	void ScriptLoader::Message(const asSMessageInfo& msg)
	{
		if (_messageSink != nullptr) {
			_messageSink->push_back({ msg.section != nullptr ? String(msg.section) : String(), msg.row, msg.col, msg.type, msg.message });
		}

		// The log is written to the disk after every error, a script can have any number of them
		constexpr std::uint32_t MaxLoggedMessages = 1000;
		if (++_messageCount > MaxLoggedMessages) {
			return;
		}
#if defined(WITH_ANGELSCRIPT_DEBUGGER)
		if (ScriptDebugger::IsEnabled()) {
			const char* kind = (msg.type == asMSGTYPE_ERROR ? "error" : msg.type == asMSGTYPE_WARNING ? "warning" : "info");
			ScriptDebugger::Output(msg.section != nullptr && msg.section[0] != '\0'
				? Death::format("{}({},{}): {}: {}", msg.section, msg.row, msg.col, kind, msg.message)
				: Death::format("{}: {}", kind, msg.message), msg.type == asMSGTYPE_ERROR);
		}
#endif
#if defined(DEATH_TRACE)
		TraceLevel level;
		switch (msg.type) {
			case asMSGTYPE_ERROR: level = TraceLevel::Error; break;
			case asMSGTYPE_WARNING: level = TraceLevel::Warning; break;
			default: level = TraceLevel::Info; break;
		}

		if (msg.section != nullptr && msg.section[0] != '\0') {
			__DEATH_TRACE(level, "AngelScript!", "{}:{}({}): {}", msg.section, msg.row, msg.col, msg.message);
		} else {
			__DEATH_TRACE(level, "AngelScript!", "{}", msg.message);
		}
#else
		static_cast<void>(msg);
#endif
	}

	void ScriptLoader::LogException(asIScriptContext* ctx)
	{
#if defined(DEATH_TRACE)
		// The log is written to the disk after every error, and a function can fail in every tick
		constexpr std::uint32_t MaxLoggedPerLine = 20;

		int column = 0; const char* sectionName = nullptr;
		std::int32_t line = ctx->GetExceptionLineNumber(&column, &sectionName);
		asIScriptFunction* function = ctx->GetExceptionFunction();
		auto _this = static_cast<ScriptLoader*>(ctx->GetEngine()->GetUserData(EngineToOwner));
		std::uint32_t count = ++_this->_exceptionCounts[(std::uint64_t(std::uint32_t(function->GetId())) << 32) | std::uint32_t(line)];
		if (count <= MaxLoggedPerLine) {
			__DEATH_TRACE(TraceLevel::Error, "AngelScript!", "An exception \"{}\" occurred in \"{}\" (called from \"{}:{}({})\"){}",
				ctx->GetExceptionString(), function->GetDeclaration(), sectionName, line, column,
				count == MaxLoggedPerLine ? ", more of them there aren't logged" : "");
		}
#else
		static_cast<void>(ctx);
#endif
	}

	ScriptPhaseTimer::ScriptPhaseTimer(ScriptPhase phase)
		: _name(nullptr)
	{
		if (FrameStatistics::IsEnabled()) {
			switch (phase) {
				case ScriptPhase::Sync: _name = "Script sync"; break;
				case ScriptPhase::Particles: _name = "Script particles"; break;
				default: _name = "Script draw"; break;
			}
			_start = TimeStamp::Now();
		}
	}

	ScriptPhaseTimer::~ScriptPhaseTimer()
	{
		if (_name != nullptr) {
			FrameStatistics::AddCounter(_name, _start.GetMillisecondsSince(), FrameStatistics::Unit::Milliseconds);
		}
	}
}

#endif