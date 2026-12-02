#pragma once

#if (defined(WITH_ANGELSCRIPT) && defined(WITH_ANGELSCRIPT_DEBUGGER)) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../Main.h"

#include <angelscript.h>

#include <Containers/StringView.h>

using namespace Death::Containers;

namespace Jazz2::Scripting
{
	/**
		@brief Debugger of scripts over the Debug Adapter Protocol

		The game is the debug adapter itself, an editor connects to it over TCP on the local machine and speaks DAP
		(see @ref DapChannel): breakpoints, stepping, the call stack, variables and evaluation of variables (see
		@ref ScriptInspector), and the messages of scripts as output. It's started by `/script-debug[:port]` on the
		command line (see @ref LevelScriptLoader::HandleCommandLine()), scripts are then compiled with the information
		about lines also in release builds. With `/script-debug-wait`, the game waits for an editor to set its
		breakpoints before it continues. Everything runs on the main thread - while a script is stopped, the game waits
		in the debugger. Lines of scripts are watched only while an editor is connected.
	*/
	class ScriptDebugger
	{
	public:
		/** @brief Default port the debugger listens on */
		static constexpr std::uint16_t DefaultPort = 29170;

		ScriptDebugger() = delete;

		/** @brief Starts listening on the port, with @p waitForEditor it waits up to @p waitMs for an editor to be configured */
		static bool Start(std::uint16_t port, bool waitForEditor, std::uint32_t waitMs = 15000);
		/** @brief Tells the editor the game ends and stops listening */
		static void Stop();
		/** @brief Returns `true` if the debugger was started */
		static bool IsEnabled();
		/** @brief Accepts an editor and handles its requests, called once per frame */
		static void Poll();

		/** @brief Sets the context up for debugging, called when a context is handed out to run a script */
		static void OnContextRequested(asIScriptContext* ctx);
		/** @brief Called when a context returns to the pool */
		static void OnContextReturned(asIScriptContext* ctx);
		/** @brief Called before an engine is released, the names of its sections are released with it */
		static void OnEngineDestroyed(asIScriptEngine* engine);
		/** @brief Sends a message of a script or of the compiler to the editor, from another thread once the main thread polls */
		static void Output(StringView text, bool isError = false);
	};
}

#endif
