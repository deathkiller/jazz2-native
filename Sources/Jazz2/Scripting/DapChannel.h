#pragma once

#if (defined(WITH_ANGELSCRIPT) && defined(WITH_ANGELSCRIPT_DEBUGGER)) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../Main.h"

#include <Containers/StringView.h>

#include <string>

using namespace Death::Containers;

namespace Jazz2::Scripting
{
	/**
		@brief Connection of @ref ScriptDebugger with an editor over TCP on the local machine

		Carries messages of the Debug Adapter Protocol, each framed by a `Content-Length` header and an empty line.
		One editor is connected at a time, another one is accepted once it disconnects. Nothing blocks except
		@ref Wait(). A connection that sends anything else than `Content-Length` headers is closed, so a request of
		a web page to the port can't reach the debugger.
	*/
	class DapChannel
	{
	public:
		DapChannel();
		~DapChannel();

		DapChannel(const DapChannel&) = delete;
		DapChannel& operator=(const DapChannel&) = delete;

		/** @brief Returns `true` if an editor is connected */
		bool IsConnected() const;

		/** @brief Listens on the port of the local machine, returns `false` if it can't */
		bool Listen(std::uint16_t port);
		/** @brief Accepts an editor that is waiting if none is connected, returns `true` if one was accepted */
		bool Accept();
		/** @brief Waits up to @p timeoutMs for data of the editor, or for an editor to connect if none is */
		void Wait(std::int32_t timeoutMs);
		/** @brief Returns `true` with the body of the next complete message of the editor in @p message */
		bool Receive(std::string& message);
		/** @brief Sends a message to the editor, which is disconnected if it can't be sent */
		void Send(StringView message);
		/** @brief Disconnects the editor */
		void Disconnect();

	private:
#if defined(DEATH_TARGET_WINDOWS)
		using SocketHandle = std::uintptr_t;
#else
		using SocketHandle = std::int32_t;
#endif

		SocketHandle _listener;
		SocketHandle _client;
		// What the editor sent that isn't a complete message yet
		std::string _incoming;
	};
}

#endif
