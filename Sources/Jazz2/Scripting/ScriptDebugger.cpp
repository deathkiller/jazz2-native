#if defined(WITH_ANGELSCRIPT) && defined(WITH_ANGELSCRIPT_DEBUGGER)

#include <CommonWindows.h>

#include "ScriptDebugger.h"
#include "DapChannel.h"
#include "LevelScriptLoader.h"
#include "ScriptInspector.h"

#include "../../nCine/Application.h"
#include "../../nCine/Base/HashMap.h"
#include "../../nCine/Base/TimeStamp.h"

#include <Base/Format.h>
#include <Containers/String.h>
#include <Containers/StringConcatenable.h>
#include <Core/Json/JsonDocument.h>
#include <Core/Json/JsonValue.h>
#include <IO/FileSystem.h>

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
using namespace Death::Json;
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

			void Send(const JsonValue& message);
			void SendResponse(JsonElement request, JsonValue body, bool success = true, StringView message = {});
			void SendEvent(StringView name, JsonValue body);
			void Handle(JsonElement request);

			void StopAt(asIScriptContext* ctx, StringView reason, StringView text);
			const SectionPaths& PathOfSection(const char* section);
			bool HasBreakpoint(const char* section, std::int32_t line);

			JsonValue StackTrace(JsonElement args);
			JsonValue Scopes(JsonElement args);
			JsonValue Variables(JsonElement args);
		};

		// Read by other threads, only the main thread starts and stops the session
		std::atomic<DebuggerSession*> _session(nullptr);
		// Only scripts of the main thread are debugged, the output of others waits for it
		std::thread::id _mainThread;
		std::mutex _queuedOutputLock;
		std::vector<std::pair<String, bool>> _queuedOutput;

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
			JsonDocument request;
			if (request.Parse(StringView(message.data(), message.size()), JsonReadFlags::Relaxed) && request.GetRoot().IsObject()) {
				Handle(request);
			} else if (!_initialized) {
				_channel.Disconnect();
			}
		}
	}

	void DebuggerSession::Send(const JsonValue& message)
	{
		if (_channel.IsConnected()) {
			_channel.Send(message.ToString());
		}
	}

	void DebuggerSession::SendResponse(JsonElement request, JsonValue body, bool success, StringView message)
	{
		JsonValue response = JsonValue::MakeObject();
		response.Set("seq"_s, _outgoingSeq++);
		response.Set("type"_s, "response"_s);
		response.Set("request_seq"_s, request.GetInt64("seq"_s));
		response.Set("command"_s, request.GetString("command"_s));
		response.Set("success"_s, success);
		if (!message.empty()) {
			response.Set("message"_s, message);
		}
		if (!body.IsNull()) {
			response.Set("body"_s, Death::move(body));
		}
		Send(response);
	}

	void DebuggerSession::SendEvent(StringView name, JsonValue body)
	{
		JsonValue event = JsonValue::MakeObject();
		event.Set("seq"_s, _outgoingSeq++);
		event.Set("type"_s, "event"_s);
		event.Set("event"_s, name);
		if (!body.IsNull()) {
			event.Set("body"_s, Death::move(body));
		}
		Send(event);
	}

	void DebuggerSession::FlushOutput()
	{
		std::vector<std::pair<String, bool>> queued;
		{
			std::unique_lock lock(_queuedOutputLock);
			queued.swap(_queuedOutput);
		}
		if (!_channel.IsConnected()) {
			return;
		}
		for (auto& [text, isError] : queued) {
			JsonValue body = JsonValue::MakeObject();
			body.Set("category"_s, isError ? "stderr"_s : "console"_s);
			body.Set("output"_s, String(text + "\n"_s));
			SendEvent("output"_s, Death::move(body));
		}
	}

	void DebuggerSession::SendTerminated()
	{
		if (!_channel.IsConnected()) {
			return;
		}
		SendEvent("terminated"_s, JsonValue());
		JsonValue exited = JsonValue::MakeObject();
		exited.Set("exitCode"_s, 0);
		SendEvent("exited"_s, Death::move(exited));
	}

	// ------------------------------------------------------------------ requests

	void DebuggerSession::Handle(JsonElement request)
	{
		String command = request.GetString("command"_s);
		JsonElement args = request["arguments"_s];

		// An editor starts with `initialize`, a connection that doesn't isn't one
		if (!_initialized) {
			if (command != "initialize"_s) {
				_channel.Disconnect();
				return;
			}
			_initialized = true;
		}

		if (command == "initialize"_s) {
			JsonValue body = JsonValue::MakeObject();
			body.Set("supportsConfigurationDoneRequest"_s, true);
			body.Set("supportsEvaluateForHovers"_s, true);
			body.Set("supportsTerminateRequest"_s, true);
			body.Set("supportsDelayedStackTraceLoading"_s, true);
			JsonValue filter = JsonValue::MakeObject();
			filter.Set("filter"_s, "exceptions"_s);
			filter.Set("label"_s, "Script exceptions"_s);
			filter.Set("description"_s, "Stops where a script raises an exception, e.g. a null handle or an index out of range"_s);
			filter.Set("default"_s, true);
			body.GetOrAdd("exceptionBreakpointFilters"_s).Append(Death::move(filter));
			SendResponse(request, Death::move(body));
			SendEvent("initialized"_s, JsonValue());
		} else if (command == "launch"_s || command == "attach"_s) {
			SendResponse(request, JsonValue());
		} else if (command == "setBreakpoints"_s) {
			String path = ScriptLoader::NormalizePath(args["source"_s].GetString("path"_s));
			std::vector<std::int32_t> lines;
			JsonValue body = JsonValue::MakeObject();
			JsonValue& verified = body.Set("breakpoints"_s, JsonValue::MakeArray());
			JsonElement breakpoints = args["breakpoints"_s];
			if (breakpoints.IsArray()) {
				for (JsonElement breakpoint : breakpoints.GetElements()) {
					std::int32_t line = breakpoint.GetInt32("line"_s, 0);
					lines.push_back(line);
					JsonValue entry = JsonValue::MakeObject();
					entry.Set("verified"_s, true);
					entry.Set("line"_s, line);
					verified.Append(Death::move(entry));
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
			JsonElement filters = args["filters"_s];
			if (filters.IsArray()) {
				for (JsonElement filter : filters.GetElements()) {
					_breakOnExceptions |= (filter.AsString() == "exceptions"_s);
				}
			}
			SendResponse(request, JsonValue());
		} else if (command == "configurationDone"_s) {
			_configured = true;
			SendResponse(request, JsonValue());
		} else if (command == "threads"_s) {
			JsonValue thread = JsonValue::MakeObject();
			thread.Set("id"_s, 1);
			thread.Set("name"_s, "Scripts"_s);
			JsonValue body = JsonValue::MakeObject();
			body.GetOrAdd("threads"_s).Append(Death::move(thread));
			SendResponse(request, Death::move(body));
		} else if (command == "stackTrace"_s) {
			SendResponse(request, StackTrace(args));
		} else if (command == "scopes"_s) {
			SendResponse(request, Scopes(args));
		} else if (command == "variables"_s) {
			SendResponse(request, Variables(args));
		} else if (command == "evaluate"_s) {
			InspectedValue result;
			if (_inspector.Evaluate(args.GetString("expression"_s), asUINT(args.GetInt32("frameId"_s, 0)), result)) {
				JsonValue body = JsonValue::MakeObject();
				body.Set("result"_s, result.Value);
				body.Set("type"_s, result.Type);
				body.Set("variablesReference"_s, result.ChildRef);
				if (result.IndexedCount > 0) {
					body.Set("indexedVariables"_s, result.IndexedCount);
				}
				SendResponse(request, Death::move(body));
			} else {
				SendResponse(request, JsonValue(), false, "Not available"_s);
			}
		} else if (command == "continue"_s) {
			JsonValue body = JsonValue::MakeObject();
			body.Set("allThreadsContinued"_s, true);
			SendResponse(request, Death::move(body));
			_stepMode = StepMode::None;
			_paused = false;
		} else if (command == "next"_s || command == "stepIn"_s || command == "stepOut"_s) {
			SendResponse(request, JsonValue());
			_stepMode = (command == "next"_s ? StepMode::Over : command == "stepIn"_s ? StepMode::Into : StepMode::Out);
			_paused = false;
		} else if (command == "pause"_s) {
			_pauseRequested = true;
			SendResponse(request, JsonValue());
		} else if (command == "disconnect"_s || command == "terminate"_s) {
			bool terminate = (command == "terminate"_s || args.GetBool("terminateDebuggee"_s, false));
			SendResponse(request, JsonValue());
			_channel.Disconnect();
			if (terminate) {
				theApplication().Quit();
			}
		} else {
			SendResponse(request, JsonValue(), false, "Not supported"_s);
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

		JsonValue body = JsonValue::MakeObject();
		body.Set("reason"_s, reason);
		body.Set("threadId"_s, 1);
		body.Set("allThreadsStopped"_s, true);
		if (!text.empty()) {
			body.Set("text"_s, text);
			body.Set("description"_s, text);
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

	JsonValue DebuggerSession::StackTrace(JsonElement args)
	{
		JsonValue body = JsonValue::MakeObject();
		asIScriptContext* ctx = _inspector.GetContext();
		asUINT count = (ctx != nullptr ? ctx->GetCallstackSize() : 0);
		body.Set("totalFrames"_s, count);
		JsonValue& frames = body.Set("stackFrames"_s, JsonValue::MakeArray());

		// An editor asks for the frames of a deep stack by pages
		std::uint32_t start = args.GetUInt32("startFrame"_s, 0);
		std::uint32_t levels = args.GetUInt32("levels"_s, 0);
		std::uint64_t end = (levels > 0 ? std::min<std::uint64_t>(std::uint64_t(start) + levels, count) : count);
		for (std::uint64_t i = start; i < end; i++) {
			asIScriptFunction* func = ctx->GetFunction(asUINT(i));
			if (func == nullptr) {
				continue;
			}
			int column = 0;
			const char* section = nullptr;
			std::int32_t line = ctx->GetLineNumber(asUINT(i), &column, &section);
			JsonValue frame = JsonValue::MakeObject();
			frame.Set("id"_s, std::int32_t(i));
			frame.Set("name"_s, func->GetDeclaration(true, true, false));
			frame.Set("line"_s, line);
			frame.Set("column"_s, column > 0 ? column : 1);
			if (section != nullptr && section[0] != '\0') {
				const String& path = PathOfSection(section).Display;
				JsonValue source = JsonValue::MakeObject();
				source.Set("name"_s, fs::GetFileName(path));
				source.Set("path"_s, path);
				frame.Set("source"_s, Death::move(source));
			}
			frames.Append(Death::move(frame));
		}
		return body;
	}

	JsonValue DebuggerSession::Scopes(JsonElement args)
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

		JsonValue body = JsonValue::MakeObject();
		JsonValue& scopes = body.Set("scopes"_s, JsonValue::MakeArray());
		asUINT frame = asUINT(args.GetInt32("frameId"_s, -1));
		for (const auto& scope : ScopesOfFrame) {
			std::int32_t reference = _inspector.GetScope(frame, scope.Kind);
			if (reference > 0) {
				JsonValue entry = JsonValue::MakeObject();
				entry.Set("name"_s, scope.Name);
				entry.Set("variablesReference"_s, reference);
				entry.Set("expensive"_s, scope.Expensive);
				scopes.Append(Death::move(entry));
			}
		}
		return body;
	}

	JsonValue DebuggerSession::Variables(JsonElement args)
	{
		JsonValue body = JsonValue::MakeObject();
		JsonValue& variables = body.Set("variables"_s, JsonValue::MakeArray());
		// An editor asks for the items of a large array by pages
		String filterName = args.GetString("filter"_s);
		ScriptInspector::ChildFilter filter = (filterName == "indexed"_s ? ScriptInspector::ChildFilter::Indexed
			: filterName == "named"_s ? ScriptInspector::ChildFilter::Named : ScriptInspector::ChildFilter::All);
		SmallVector<InspectedValue, 0> children;
		_inspector.GetChildren(args.GetInt32("variablesReference"_s, 0), filter, args.GetUInt32("start"_s, 0),
			args.GetUInt32("count"_s, 0), children);
		for (const InspectedValue& child : children) {
			JsonValue entry = JsonValue::MakeObject();
			entry.Set("name"_s, child.Name);
			entry.Set("type"_s, child.Type);
			entry.Set("value"_s, child.Value);
			entry.Set("variablesReference"_s, child.ChildRef);
			if (child.IndexedCount > 0) {
				entry.Set("indexedVariables"_s, child.IndexedCount);
			}
			variables.Append(Death::move(entry));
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
				_queuedOutput.emplace_back(String(text), isError);
			}
		}
		// Only the main thread talks to the editor, the output of others waits for it
		if (IsMainThread()) {
			session->FlushOutput();
		}
	}
}

#endif
