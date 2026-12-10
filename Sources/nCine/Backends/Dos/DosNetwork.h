#pragma once

#if (defined(WITH_DOS) && defined(WITH_ONLINE_MULTIPLAYER)) || defined(DOXYGEN_GENERATING_OUTPUT)

namespace nCine::Backends
{
	/**
		@brief TCP/IP stack of the MS-DOS backend

		Starts Watt-32 over the packet driver the user loaded before the game, the first time online
		multiplayer needs it. The configuration comes from `WATTCP.CFG` (see the Watt-32 documentation),
		without one the address is requested over DHCP, which can take several seconds.
	*/
	class DosNetwork
	{
	public:
		DosNetwork() = delete;

		/** @brief Starts the TCP/IP stack on the first call, returns `false` if there is no network */
		static bool EnsureInitialized();
		/** @brief Returns why the network is not available, or `nullptr` */
		static const char* GetError();
		/** @brief Processes received packets, call it once per frame before the sockets are read */
		static void Update();
	};
}

#endif
