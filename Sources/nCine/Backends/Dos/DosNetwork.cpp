#if defined(WITH_DOS) && defined(WITH_ONLINE_MULTIPLAYER)

#include "DosNetwork.h"
#include "DosPlatform.h"
#include "../../../Main.h"

#include <cstdlib>

#include <dpmi.h>

#include <Containers/StringView.h>

// Last, its macros rename many common identifiers
#include <tcp.h>

using namespace Death::Containers;

namespace nCine::Backends
{
	namespace
	{
		bool _initialized = false;
		bool _available = false;
		const char* _error = nullptr;
		char _outputLine[160];
		std::size_t _outputLength = 0;

		void FlushOutputLine()
		{
			if (_outputLength > 0) {
				LOGI("[Watt-32] {}", StringView(_outputLine, _outputLength));
				_outputLength = 0;
			}
		}

		// Watt-32 writes its messages to the console, which would draw over the picture in graphics modes
		int W32_CALL OnOutputChar(char c)
		{
			if (c == '\n' || c == '\r') {
				FlushOutputLine();
			} else if (c != '\a') {
				if (_outputLength >= sizeof(_outputLine)) {
					FlushOutputLine();
				}
				_outputLine[_outputLength++] = c;
			}
			return c;
		}

		void ReleaseNetwork()
		{
			// The packet driver would otherwise call into the program after it has ended
			sock_exit();
		}
	}

	bool DosNetwork::EnsureInitialized()
	{
		if (_initialized) {
			return _available;
		}
		_initialized = true;

		// The game keeps its own handlers of fatal signals
		setenv("WATT32-NOEXC", "1", 0);
		_outch = OnOutputChar;
		_watt_do_exit = 0;

		// Its receive buffers have to be in conventional memory, the packet driver runs in real mode
		int largestBlock = 0;
		__dpmi_allocate_dos_memory(0xFFFF, &largestBlock);
		LOGI("Starting TCP/IP stack ({} KB of conventional memory free)…", largestBlock * 16 / 1024);
		std::int32_t result = sock_init();
		FlushOutputLine();
		DosPlatform::AddRestoreHandler(ReleaseNetwork);

		if (result != 0) {
			_error = sock_init_err(result);
			LOGE("Cannot start TCP/IP stack: {} ({})", _error, result);
			return false;
		}

		_available = true;
		LOGI("TCP/IP stack started");
		return true;
	}

	const char* DosNetwork::GetError()
	{
		return _error;
	}

	void DosNetwork::Update()
	{
		// Nothing runs the stack in the background, the packets the driver queued are only handled here
		if (_available) {
			tcp_tick(nullptr);
			// The emulated card of DOSBox-X stalls a program that never yields, Watt-32 yields in its own waits too
			__dpmi_yield();
		}
	}
}

#endif
