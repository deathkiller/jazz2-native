#if defined(WITH_ANGELSCRIPT) && defined(WITH_ANGELSCRIPT_DEBUGGER)

#include <CommonWindows.h>

#include "ScriptDebugger.h"
#include "DapChannel.h"
#include "LevelScriptLoader.h"
#include "ScriptInspector.h"
#include "../Utils/JsonAccess.h"
#include "../Utils/JsonFile.h"

#include "../../nCine/Application.h"
#include "../../nCine/Base/HashMap.h"
#include "../../nCine/Base/TimeStamp.h"

#include <Base/Format.h>
#include <Containers/String.h>
#include <IO/FileSystem.h>

#include <jsoncpp/json.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace Death::Containers::Literals;
using namespace Death::IO;
using namespace Jazz2::Utils;
using namespace nCine;

namespace Jazz2::Scripting
{
	namespace
	{
		enum class StepMode {
			None,
			Into,
			Over,
			Out
		};

		// Where a script section is for the editor, a converted level runs a copy of its script in the cache
		struct SectionPaths {
			String Display;
			String Normalized;
			String CopyNormalized;
		};

		std::string ToStd(StringView text)
		{
			return std::string(text.data(), text.size());
		}

		// The Debug Adapter Protocol session with an editor, on the main thread only
		class DebuggerSession
		{
		public:
			DebuggerSession();

			bool IsConnected() const;
			bool IsConfigured() const;

			bool Listen(std::uint16_t port);
			void Poll(std::int32_t timeoutMs);
			void OnLine(asIScriptContext* ctx);
			void OnException(asIScriptContext* ctx);
			void OnContextReturned(asIScriptContext* ctx);
			void OnEngineDestroyed(asIScriptEngine* engine);
			void FlushOutput();
			void SendTerminated();

		private:
			DapChannel _channel;
			ScriptInspector _inspector;
			std::int64_t _outgoingSeq;
			bool _initialized;
			bool _configured;
			bool _breakOnExceptions;
			HashMap<String, std::vector<std::int32_t>> _breakpoints;
			HashMap<const char*, SectionPaths> _sectionPaths;
			// Lines of the breakpoints of a script section, resolved on first use after they changed
			HashMap<const char*, std::vector<std::int32_t>> _sectionBreakpoints;

			bool _paused;
			bool _pauseRequested;
			StepMode _stepMode;
			asIScriptContext* _stepContext;
			asUINT _stepDepth;

			asIScriptContext* _lastContext;
			std::int32_t _lastLine;
			asUINT _lastDepth;
			std::uint32_t _linesSincePoll;

			void Send(const Json::Value& message);
			void SendResponse(const Json::Value& request, Json::Value body, bool success = true, StringView message = {});
			void SendEvent(StringView name, Json::Value body);
			void Handle(const Json::Value& request);

			void StopAt(asIScriptContext* ctx, StringView reason, StringView text);
			const SectionPaths& PathOfSection(const char* section);
			bool HasBreakpoint(const char* section, std::int32_t line);

			Json::Value StackTrace(const Json::Value& args);
			Json::Value Scopes(const Json::Value& args);
			Json::Value Variables(const Json::Value& args);
		};

		// Read by other threads, only the main thread starts and stops the session
		std::atomic<DebuggerSession*> _session(nullptr);
		// Only scripts of the main thread are debugged, the output of others waits for it
		std::thread::id _mainThread;
		std::mutex _queuedOutputLock;
		std::vector<std::pair<std::string, bool>> _queuedOutput;

		bool IsMainThread()
		{
			return (std::this_thread::get_id() == _mainThread);
		}
	}

	// ------------------------------------------------------------------ connection

	DebuggerSession::DebuggerSession()
		: _outgoingSeq(1), _initialized(false), _configured(false), _breakOnExceptions(true), _paused(false), _pauseRequested(false),
			_stepMode(StepMode::None), _stepContext(nullptr), _stepDepth(0), _lastContext(nullptr), _lastLine(-1), _lastDepth(0),
			_linesSincePoll(0)
	{
	}

	bool DebuggerSession::IsConnected() const
	{
		return _channel.IsConnected();
	}

	bool DebuggerSession::IsConfigured() const
	{
		return (_configured && _channel.IsConnected());
	}

	bool DebuggerSession::Listen(std::uint16_t port)
	{
		return _channel.Listen(port);
	}

	void DebuggerSession::Poll(std::int32_t timeoutMs)
	{
		FlushOutput();
		if (timeoutMs > 0) {
			_channel.Wait(timeoutMs);
		}
		if (_channel.Accept()) {
			// Nothing of the previous editor is kept
			_initialized = false;
			_configured = false;
			_breakOnExceptions = true;
			_breakpoints.clear();
			_sectionBreakpoints.clear();
			_pauseRequested = false;
			_stepMode = StepMode::None;
			_stepContext = nullptr;
		}

		std::string message;
		while (_channel.Receive(message)) {
			Json::Value request;
			if (JsonFile::Parse(StringView(message.data(), message.size()), request) && request.isObject()) {
				Handle(request);
			} else if (!_initialized) {
				_channel.Disconnect();
			}
		}
	}

	void DebuggerSession::Send(const Json::Value& message)
	{
		if (_channel.IsConnected()) {
			std::string text = JsonFile::ToString(message, true);
			_channel.Send(StringView(text.data(), text.size()));
		}
	}

	void DebuggerSession::SendResponse(const Json::Value& request, Json::Value body, bool success, StringView message)
	{
		Json::Value response(Json::objectValue);
		response["seq"] = Json::Int64(_outgoingSeq++);
		response["type"] = "response";
		response["request_seq"] = JsonAccess::Member(request, "seq");
		response["command"] = JsonAccess::Member(request, "command");
		response["success"] = success;
		if (!message.empty()) {
			response["message"] = ToStd(message);
		}
		if (!body.isNull()) {
			response["body"] = Death::move(body);
		}
		Send(response);
	}

	void DebuggerSession::SendEvent(StringView name, Json::Value body)
	{
		Json::Value event(Json::objectValue);
		event["seq"] = Json::Int64(_outgoingSeq++);
		event["type"] = "event";
		event["event"] = ToStd(name);
		if (!body.isNull()) {
			event["body"] = Death::move(body);
		}
		Send(event);
	}

	void DebuggerSession::FlushOutput()
	{
		std::vector<std::pair<std::string, bool>> queued;
		{
			std::unique_lock lock(_queuedOutputLock);
			queued.swap(_queuedOutput);
		}
		if (!_channel.IsConnected()) {
			return;
		}
		for (auto& [text, isError] : queued) {
			Json::Value body(Json::objectValue);
			body["category"] = (isError ? "stderr" : "console");
			body["output"] = text + "\n";
			SendEvent("output"_s, Death::move(body));
		}
	}

	void DebuggerSession::SendTerminated()
	{
		if (!_channel.IsConnected()) {
			return;
		}
		SendEvent("terminated"_s, Json::Value());
		Json::Value exited(Json::objectValue);
		exited["exitCode"] = 0;
		SendEvent("exited"_s, Death::move(exited));
	}

	// ------------------------------------------------------------------ requests

	void DebuggerSession::Handle(const Json::Value& request)
	{
		String command = JsonAccess::GetString(request, "command");
		const Json::Value& args = JsonAccess::Member(request, "arguments");

		// An editor starts with `initialize`, a connection that doesn't isn't one
		if (!_initialized) {
			if (command != "initialize"_s) {
				_channel.Disconnect();
				return;
			}
			_initialized = true;
		}

		if (command == "initialize"_s) {
			Json::Value body(Json::objectValue);
			body["supportsConfigurationDoneRequest"] = true;
			body["supportsEvaluateForHovers"] = true;
			body["supportsTerminateRequest"] = true;
			body["supportsDelayedStackTraceLoading"] = true;
			Json::Value filter(Json::objectValue);
			filter["filter"] = "exceptions";
			filter["label"] = "Script exceptions";
			filter["description"] = "Stops where a script raises an exception, e.g. a null handle or an index out of range";
			filter["default"] = true;
			body["exceptionBreakpointFilters"].append(filter);
			SendResponse(request, Death::move(body));
			SendEvent("initialized"_s, Json::Value());
		} else if (command == "launch"_s || command == "attach"_s) {
			SendResponse(request, Json::Value());
		} else if (command == "setBreakpoints"_s) {
			String path = ScriptLoader::NormalizePath(JsonAccess::GetString(JsonAccess::Member(args, "source"), "path"));
			std::vector<std::int32_t> lines;
			Json::Value body(Json::objectValue);
			Json::Value& verified = (body["breakpoints"] = Json::Value(Json::arrayValue));
			const Json::Value& breakpoints = JsonAccess::Member(args, "breakpoints");
			if (breakpoints.isArray()) {
				for (const Json::Value& breakpoint : breakpoints) {
					std::int32_t line = JsonAccess::GetInt(breakpoint, "line", 0);
					lines.push_back(line);
					Json::Value entry(Json::objectValue);
					entry["verified"] = true;
					entry["line"] = line;
					verified.append(Death::move(entry));
				}
			}
			if (lines.empty()) {
				_breakpoints.erase(path);
			} else {
				_breakpoints[path] = Death::move(lines);
			}
			_sectionBreakpoints.clear();
			SendResponse(request, Death::move(body));
		} else if (command == "setExceptionBreakpoints"_s) {
			_breakOnExceptions = false;
			const Json::Value& filters = JsonAccess::Member(args, "filters");
			if (filters.isArray()) {
				for (const Json::Value& filter : filters) {
					_breakOnExceptions |= (JsonAccess::ToString(filter) == "exceptions"_s);
				}
			}
			SendResponse(request, Json::Value());
		} else if (command == "configurationDone"_s) {
			_configured = true;
			SendResponse(request, Json::Value());
		} else if (command == "threads"_s) {
			Json::Value thread(Json::objectValue);
			thread["id"] = 1;
			thread["name"] = "Scripts";
			Json::Value body(Json::objectValue);
			body["threads"].append(thread);
			SendResponse(request, Death::move(body));
		} else if (command == "stackTrace"_s) {
			SendResponse(request, StackTrace(args));
		} else if (command == "scopes"_s) {
			SendResponse(request, Scopes(args));
		} else if (command == "variables"_s) {
			SendResponse(request, Variables(args));
		} else if (command == "evaluate"_s) {
			InspectedValue result;
			if (_inspector.Evaluate(JsonAccess::GetString(args, "expression"), asUINT(JsonAccess::GetInt(args, "frameId", 0)), result)) {
				Json::Value body(Json::objectValue);
				body["result"] = ToStd(result.Value);
				body["type"] = ToStd(result.Type);
				body["variablesReference"] = result.ChildRef;
				if (result.IndexedCount > 0) {
					body["indexedVariables"] = result.IndexedCount;
				}
				SendResponse(request, Death::move(body));
			} else {
				SendResponse(request, Json::Value(), false, "Not available"_s);
			}
		} else if (command == "continue"_s) {
			Json::Value body(Json::objectValue);
			body["allThreadsContinued"] = true;
			SendResponse(request, Death::move(body));
			_stepMode = StepMode::None;
			_paused = false;
		} else if (command == "next"_s || command == "stepIn"_s || command == "stepOut"_s) {
			SendResponse(request, Json::Value());
			_stepMode = (command == "next"_s ? StepMode::Over : command == "stepIn"_s ? StepMode::Into : StepMode::Out);
			_paused = false;
		} else if (command == "pause"_s) {
			_pauseRequested = true;
			SendResponse(request, Json::Value());
		} else if (command == "disconnect"_s || command == "terminate"_s) {
			bool terminate = (command == "terminate"_s || JsonAccess::GetBool(args, "terminateDebuggee", false));
			SendResponse(request, Json::Value());
			_channel.Disconnect();
			if (terminate) {
				theApplication().Quit();
			}
		} else {
			SendResponse(request, Json::Value(), false, "Not supported"_s);
		}
	}

	// ------------------------------------------------------------------ stopping

	const SectionPaths& DebuggerSession::PathOfSection(const char* section)
	{
		auto it = _sectionPaths.find(section);
		if (it != _sectionPaths.end()) {
			return it->second;
		}

		SectionPaths paths;
		paths.Display = ScriptLoader::RealPath(section != nullptr ? StringView(section) : StringView());
		paths.Normalized = ScriptLoader::NormalizePath(paths.Display);

		// A level converted from the original game runs a copy of its script, the editor has the original in `Source`
		bool isIdentical;
		String original = (section != nullptr ? LevelScriptLoader::FindOriginalScript(section, isIdentical) : String());
		if (!original.empty()) {
			original = ScriptLoader::RealPath(original);
			if (isIdentical) {
				paths.CopyNormalized = Death::move(paths.Normalized);
				paths.Display = Death::move(original);
				paths.Normalized = ScriptLoader::NormalizePath(paths.Display);
			} else {
				ScriptDebugger::Output(Death::format("{} differs from {}, the game runs the copy - convert the level again to debug the original",
					paths.Display, original), true);
			}
		}
		return _sectionPaths.emplace(section, Death::move(paths)).first->second;
	}

	bool DebuggerSession::HasBreakpoint(const char* section, std::int32_t line)
	{
		if (section == nullptr) {
			return false;
		}
		// The paths of a section are compared once, until the breakpoints change
		auto it = _sectionBreakpoints.find(section);
		if (it == _sectionBreakpoints.end()) {
			std::vector<std::int32_t> lines;
			const SectionPaths& paths = PathOfSection(section);
			for (const String* path : { &paths.Normalized, &paths.CopyNormalized }) {
				auto found = (!path->empty() ? _breakpoints.find(*path) : _breakpoints.end());
				if (found != _breakpoints.end()) {
					lines.insert(lines.end(), found->second.begin(), found->second.end());
				}
			}
			it = _sectionBreakpoints.emplace(section, Death::move(lines)).first;
		}
		return (std::find(it->second.begin(), it->second.end(), line) != it->second.end());
	}

	void DebuggerSession::OnLine(asIScriptContext* ctx)
	{
		if (!IsConfigured() || !IsMainThread()) {
			return;
		}
		// A script in an endless loop can still be paused
		if (++_linesSincePoll >= 4096) {
			_linesSincePoll = 0;
			Poll(0);
			if (!IsConfigured()) {
				return;
			}
		}

		// Most lines can't stop, they cost as little as possible
		bool stepping = (_pauseRequested || _stepMode != StepMode::None);
		if (!stepping && _breakpoints.empty()) {
			_lastContext = nullptr;
			return;
		}
		const char* section = nullptr;
		std::int32_t line = ctx->GetLineNumber(0, nullptr, &section);
		bool atBreakpoint = (!_breakpoints.empty() && HasBreakpoint(section, line));
		if (!stepping && !atBreakpoint) {
			_lastContext = nullptr;
			return;
		}

		asUINT depth = ctx->GetCallstackSize();
		// The same statement can have more line cues, it's stopped at once
		if (ctx == _lastContext && line == _lastLine && depth == _lastDepth) {
			return;
		}
		_lastContext = ctx;
		_lastLine = line;
		_lastDepth = depth;

		StringView reason;
		if (_pauseRequested) {
			reason = "pause"_s;
		} else if (_stepMode == StepMode::Into) {
			reason = "step"_s;
		} else if (_stepMode == StepMode::Over && (_stepContext == nullptr || (ctx == _stepContext && depth <= _stepDepth))) {
			reason = "step"_s;
		} else if (_stepMode == StepMode::Out && (_stepContext == nullptr || (ctx == _stepContext && depth < _stepDepth))) {
			reason = "step"_s;
		} else if (atBreakpoint) {
			reason = "breakpoint"_s;
		}
		if (!reason.empty()) {
			StopAt(ctx, reason, {});
		}
	}

	void DebuggerSession::OnException(asIScriptContext* ctx)
	{
		// An exception the script catches itself is a part of what it does
		if (!IsMainThread() || !_channel.IsConnected() || ctx->WillExceptionBeCaught()) {
			return;
		}
		const char* section = nullptr;
		std::int32_t line = ctx->GetExceptionLineNumber(nullptr, &section);
		ScriptDebugger::Output(Death::format("Exception \"{}\" in {}:{}", ctx->GetExceptionString(), section != nullptr ? section : "?", line), true);
		if (IsConfigured() && _breakOnExceptions) {
			StopAt(ctx, "exception"_s, ctx->GetExceptionString());
		}
	}

	void DebuggerSession::StopAt(asIScriptContext* ctx, StringView reason, StringView text)
	{
		_paused = true;
		_pauseRequested = false;
		_stepMode = StepMode::None;
		_inspector.SetContext(ctx);

		Json::Value body(Json::objectValue);
		body["reason"] = ToStd(reason);
		body["threadId"] = 1;
		body["allThreadsStopped"] = true;
		if (!text.empty()) {
			body["text"] = ToStd(text);
			body["description"] = ToStd(text);
		}
		SendEvent("stopped"_s, Death::move(body));

		// Window messages aren't handled while stopped, their callbacks could run scripts again
		while (_paused && _channel.IsConnected()) {
			Poll(30);
		}

		_paused = false;
		_inspector.Release();
		if (_stepMode != StepMode::None) {
			_stepContext = ctx;
			_stepDepth = ctx->GetCallstackSize();
			// The line it stopped on doesn't count as the next one
			_lastContext = ctx;
		}
	}

	void DebuggerSession::OnContextReturned(asIScriptContext* ctx)
	{
		if (!IsMainThread()) {
			return;
		}
		if (_lastContext == ctx) {
			_lastContext = nullptr;
			_lastLine = -1;
		}
		// The stepped script finished, the next line of any script is the next step
		if (_stepContext == ctx) {
			_stepContext = nullptr;
		}
	}

	void DebuggerSession::OnEngineDestroyed(asIScriptEngine* engine)
	{
		if (!IsMainThread()) {
			return;
		}
		// The names of sections are owned by the engine, another one can have them at the same addresses
		_sectionPaths.clear();
		_sectionBreakpoints.clear();
		_lastContext = nullptr;
		_stepContext = nullptr;
		_inspector.OnEngineDestroyed(engine);
	}

	// ------------------------------------------------------------------ inspection

	Json::Value DebuggerSession::StackTrace(const Json::Value& args)
	{
		Json::Value body(Json::objectValue);
		Json::Value& frames = (body["stackFrames"] = Json::Value(Json::arrayValue));
		asIScriptContext* ctx = _inspector.GetContext();
		asUINT count = (ctx != nullptr ? ctx->GetCallstackSize() : 0);
		body["totalFrames"] = std::int32_t(count);

		// An editor asks for the frames of a deep stack by pages
		std::uint32_t start = JsonAccess::GetUInt(args, "startFrame", 0);
		std::uint32_t levels = JsonAccess::GetUInt(args, "levels", 0);
		std::uint64_t end = (levels > 0 ? std::min<std::uint64_t>(std::uint64_t(start) + levels, count) : count);
		for (std::uint64_t i = start; i < end; i++) {
			asIScriptFunction* func = ctx->GetFunction(asUINT(i));
			if (func == nullptr) {
				continue;
			}
			std::int32_t column = 0;
			const char* section = nullptr;
			std::int32_t line = ctx->GetLineNumber(asUINT(i), &column, &section);
			Json::Value frame(Json::objectValue);
			frame["id"] = std::int32_t(i);
			frame["name"] = func->GetDeclaration(true, true, false);
			frame["line"] = line;
			frame["column"] = (column > 0 ? column : 1);
			if (section != nullptr && section[0] != '\0') {
				const String& path = PathOfSection(section).Display;
				Json::Value source(Json::objectValue);
				source["name"] = ToStd(fs::GetFileName(path));
				source["path"] = ToStd(path);
				frame["source"] = Death::move(source);
			}
			frames.append(Death::move(frame));
		}
		return body;
	}

	Json::Value DebuggerSession::Scopes(const Json::Value& args)
	{
		static const struct {
			const char* Name;
			ScriptInspector::Scope Kind;
			bool Expensive;
		} ScopesOfFrame[] = {
			{ "Locals", ScriptInspector::Scope::Locals, false },
			{ "this", ScriptInspector::Scope::This, false },
			{ "Script globals", ScriptInspector::Scope::ScriptGlobals, false },
			{ "Game globals", ScriptInspector::Scope::GameGlobals, true }
		};

		Json::Value body(Json::objectValue);
		Json::Value& scopes = (body["scopes"] = Json::Value(Json::arrayValue));
		asUINT frame = asUINT(JsonAccess::GetInt(args, "frameId", -1));
		for (const auto& scope : ScopesOfFrame) {
			std::int32_t reference = _inspector.GetScope(frame, scope.Kind);
			if (reference > 0) {
				Json::Value entry(Json::objectValue);
				entry["name"] = scope.Name;
				entry["variablesReference"] = reference;
				entry["expensive"] = scope.Expensive;
				scopes.append(Death::move(entry));
			}
		}
		return body;
	}

	Json::Value DebuggerSession::Variables(const Json::Value& args)
	{
		Json::Value body(Json::objectValue);
		Json::Value& variables = (body["variables"] = Json::Value(Json::arrayValue));
		// An editor asks for the items of a large array by pages
		String filterName = JsonAccess::GetString(args, "filter");
		ScriptInspector::ChildFilter filter = (filterName == "indexed"_s ? ScriptInspector::ChildFilter::Indexed
			: filterName == "named"_s ? ScriptInspector::ChildFilter::Named : ScriptInspector::ChildFilter::All);
		SmallVector<InspectedValue, 0> children;
		_inspector.GetChildren(JsonAccess::GetInt(args, "variablesReference", 0), filter, JsonAccess::GetUInt(args, "start", 0),
			JsonAccess::GetUInt(args, "count", 0), children);
		for (const InspectedValue& child : children) {
			Json::Value entry(Json::objectValue);
			entry["name"] = ToStd(child.Name);
			entry["type"] = ToStd(child.Type);
			entry["value"] = ToStd(child.Value);
			entry["variablesReference"] = child.ChildRef;
			if (child.IndexedCount > 0) {
				entry["indexedVariables"] = child.IndexedCount;
			}
			variables.append(Death::move(entry));
		}
		return body;
	}

	// ------------------------------------------------------------------ public

	namespace
	{
		void LineCallback(asIScriptContext* ctx, void*)
		{
			if (DebuggerSession* session = _session.load(std::memory_order_relaxed)) {
				session->OnLine(ctx);
			}
		}

		void ExceptionCallback(asIScriptContext* ctx, void*)
		{
			if (DebuggerSession* session = _session.load(std::memory_order_relaxed)) {
				session->OnException(ctx);
			}
		}
	}

	bool ScriptDebugger::Start(std::uint16_t port, bool waitForEditor, std::uint32_t waitMs)
	{
		if (_session.load() != nullptr) {
			return true;
		}
		_mainThread = std::this_thread::get_id();
		auto session = std::make_unique<DebuggerSession>();
		if (!session->Listen(port)) {
			LOGE("Script debugger can't listen on port {}", port);
			return false;
		}
		LOGI("Script debugger listens on 127.0.0.1:{}", port);
#if defined(DEATH_TARGET_WINDOWS)
		// The window doesn't answer while a script is stopped, the system mustn't replace it with a ghost window
		::DisableProcessWindowsGhosting();
#endif
		DebuggerSession* started = session.release();
		_session.store(started);
		if (waitForEditor) {
			TimeStamp startTime = TimeStamp::Now();
			while (!started->IsConfigured() && startTime.GetMillisecondsSince() < float(waitMs)) {
				started->Poll(50);
			}
			LOGI(started->IsConfigured() ? "Script debugger: the editor is ready" : "Script debugger: no editor came, the game goes on");
		}
		return true;
	}

	void ScriptDebugger::Stop()
	{
		// Other threads only queue their output, they never use the session
		DebuggerSession* session = _session.exchange(nullptr);
		if (session != nullptr) {
			session->SendTerminated();
			delete session;
		}
		std::unique_lock lock(_queuedOutputLock);
		_queuedOutput.clear();
	}

	bool ScriptDebugger::IsEnabled()
	{
		return (_session.load() != nullptr);
	}

	void ScriptDebugger::Poll()
	{
		if (DebuggerSession* session = _session.load()) {
			session->Poll(0);
		}
	}

	void ScriptDebugger::OnContextRequested(asIScriptContext* ctx)
	{
		DebuggerSession* session = _session.load();
		if (session == nullptr || !IsMainThread()) {
			return;
		}
		// Watching the lines slows every line down, only while an editor can stop at them
		if (session->IsConfigured()) {
			ctx->SetLineCallback(asFUNCTION(LineCallback), nullptr, asCALL_CDECL);
		}
		if (session->IsConnected()) {
			ctx->SetExceptionCallback(asFUNCTION(ExceptionCallback), nullptr, asCALL_CDECL);
		}
	}

	void ScriptDebugger::OnContextReturned(asIScriptContext* ctx)
	{
		if (DebuggerSession* session = _session.load()) {
			ctx->ClearLineCallback();
			ctx->ClearExceptionCallback();
			session->OnContextReturned(ctx);
		}
	}

	void ScriptDebugger::OnEngineDestroyed(asIScriptEngine* engine)
	{
		if (DebuggerSession* session = _session.load()) {
			session->OnEngineDestroyed(engine);
		}
	}

	void ScriptDebugger::Output(StringView text, bool isError)
	{
		DebuggerSession* session = _session.load();
		if (session == nullptr) {
			return;
		}
		{
			std::unique_lock lock(_queuedOutputLock);
			if (_queuedOutput.size() < 1000) {
				_queuedOutput.emplace_back(ToStd(text), isError);
			}
		}
		// Only the main thread talks to the editor, the output of others waits for it
		if (IsMainThread()) {
			session->FlushOutput();
		}
	}
}

#endif
