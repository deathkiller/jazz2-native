#if defined(WITH_ANGELSCRIPT) && defined(WITH_ANGELSCRIPT_DEBUGGER)

#include <CommonWindows.h>

#if defined(DEATH_TARGET_WINDOWS)
#	include <winsock2.h>
#	include <ws2tcpip.h>
#	if defined(_MSC_VER)
#		pragma comment(lib, "ws2_32.lib")
#	endif
#else
#	include <arpa/inet.h>
#	include <errno.h>
#	include <fcntl.h>
#	include <netinet/in.h>
#	include <netinet/tcp.h>
#	include <poll.h>
#	include <sys/socket.h>
#	include <unistd.h>
#endif

#include "DapChannel.h"
#include "../../nCine/Base/TimeStamp.h"

#include <Base/Format.h>

using namespace Death::Containers::Literals;
using namespace nCine;

namespace Jazz2::Scripting
{
	namespace
	{
#if defined(DEATH_TARGET_WINDOWS)
		constexpr SOCKET InvalidSocket = INVALID_SOCKET;
		void CloseSocket(SOCKET s) { ::closesocket(s); }
		bool WouldBlock() { return ::WSAGetLastError() == WSAEWOULDBLOCK; }
		void SetNonBlocking(SOCKET s) { u_long mode = 1; ::ioctlsocket(s, FIONBIO, &mode); }

		void WaitFor(SOCKET s, bool forWrite, std::int32_t timeoutMs)
		{
			fd_set set;
			FD_ZERO(&set);
			FD_SET(s, &set);
			timeval timeout = { timeoutMs / 1000, (timeoutMs % 1000) * 1000 };
			::select(0, forWrite ? nullptr : &set, forWrite ? &set : nullptr, nullptr, &timeout);
		}
#else
		constexpr std::int32_t InvalidSocket = -1;
		void CloseSocket(std::int32_t s) { ::close(s); }
		bool WouldBlock() { return errno == EWOULDBLOCK || errno == EAGAIN; }
		void SetNonBlocking(std::int32_t s) { ::fcntl(s, F_SETFL, ::fcntl(s, F_GETFL, 0) | O_NONBLOCK); }

		void WaitFor(std::int32_t s, bool forWrite, std::int32_t timeoutMs)
		{
			pollfd entry = { s, short(forWrite ? POLLOUT : POLLIN), 0 };
			::poll(&entry, 1, timeoutMs);
		}
#endif

		// A write to an editor that's gone mustn't raise SIGPIPE, it would end the game
#if defined(MSG_NOSIGNAL)
		constexpr std::int32_t SendFlags = MSG_NOSIGNAL;
#else
		constexpr std::int32_t SendFlags = 0;
#endif

		// Larger headers or messages aren't of an editor
		constexpr std::size_t MaxHeaderSize = 1024;
		constexpr std::size_t MaxMessageSize = 64 * 1024 * 1024;
	}

	DapChannel::DapChannel()
		: _listener(InvalidSocket), _client(InvalidSocket)
	{
#if defined(DEATH_TARGET_WINDOWS)
		WSADATA data;
		::WSAStartup(MAKEWORD(2, 2), &data);
#endif
	}

	DapChannel::~DapChannel()
	{
		Disconnect();
		if (_listener != InvalidSocket) {
			CloseSocket(_listener);
		}
#if defined(DEATH_TARGET_WINDOWS)
		::WSACleanup();
#endif
	}

	bool DapChannel::IsConnected() const
	{
		return (_client != InvalidSocket);
	}

	bool DapChannel::Listen(std::uint16_t port)
	{
		_listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (_listener == InvalidSocket) {
			return false;
		}
		std::int32_t enable = 1;
#if defined(DEATH_TARGET_WINDOWS)
		// Another game can't listen on the same port then, an editor would connect to either of them
		::setsockopt(_listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&enable), sizeof(enable));
#else
		// The port of a game that just ended can be listened on again
		::setsockopt(_listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&enable), sizeof(enable));
#endif

		// Only on this machine, an editor of another one has no business with the scripts
		sockaddr_in address = {};
		address.sin_family = AF_INET;
		address.sin_port = htons(port);
		address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		if (::bind(_listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || ::listen(_listener, 1) != 0) {
			CloseSocket(_listener);
			_listener = InvalidSocket;
			return false;
		}
		SetNonBlocking(_listener);
		return true;
	}

	bool DapChannel::Accept()
	{
		if (_client != InvalidSocket || _listener == InvalidSocket) {
			return false;
		}
		SocketHandle client = ::accept(_listener, nullptr, nullptr);
		if (client == InvalidSocket) {
			return false;
		}
		SetNonBlocking(client);
		std::int32_t enable = 1;
		::setsockopt(client, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&enable), sizeof(enable));
#if defined(SO_NOSIGPIPE)
		// Apple has no MSG_NOSIGNAL, the socket itself doesn't raise SIGPIPE then
		::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, reinterpret_cast<const char*>(&enable), sizeof(enable));
#endif
		_client = client;
		_incoming.clear();
		LOGI("Script debugger: an editor connected");
		return true;
	}

	void DapChannel::Wait(std::int32_t timeoutMs)
	{
		SocketHandle s = (_client != InvalidSocket ? _client : _listener);
		if (s != InvalidSocket && timeoutMs > 0) {
			WaitFor(s, false, timeoutMs);
		}
	}

	bool DapChannel::Receive(std::string& message)
	{
		if (_client == InvalidSocket) {
			return false;
		}

		char buffer[8192];
		for (;;) {
			auto received = ::recv(_client, buffer, sizeof(buffer), 0);
			if (received > 0) {
				if (_incoming.size() + std::size_t(received) > MaxHeaderSize + MaxMessageSize) {
					Disconnect();
					return false;
				}
				_incoming.append(buffer, std::size_t(received));
				continue;
			}
			if (received < 0 && WouldBlock()) {
				break;
			}
			// Closed or failed
			Disconnect();
			return false;
		}

		std::size_t headerEnd = _incoming.find("\r\n\r\n");
		if (headerEnd == std::string::npos) {
			if (_incoming.size() > MaxHeaderSize) {
				Disconnect();
			}
			return false;
		}
		// Only `Content-Length` headers, a request of a web page has others
		std::size_t length = std::string::npos;
		for (std::size_t lineStart = 0; lineStart < headerEnd; ) {
			std::size_t lineEnd = _incoming.find("\r\n", lineStart);
			StringView line(_incoming.data() + lineStart, lineEnd - lineStart);
			StringView value = (line.hasPrefix("Content-Length:"_s) ? line.exceptPrefix(15).trimmed() : StringView());
			if (value.empty() || value.size() > 9) {
				Disconnect();
				return false;
			}
			length = 0;
			for (char c : value) {
				if (c < '0' || c > '9') {
					Disconnect();
					return false;
				}
				length = length * 10 + std::size_t(c - '0');
			}
			lineStart = lineEnd + 2;
		}
		if (length == std::string::npos || length > MaxMessageSize) {
			Disconnect();
			return false;
		}
		if (_incoming.size() < headerEnd + 4 + length) {
			return false;
		}
		message.assign(_incoming, headerEnd + 4, length);
		_incoming.erase(0, headerEnd + 4 + length);
		return true;
	}

	void DapChannel::Send(StringView message)
	{
		if (_client == InvalidSocket) {
			return;
		}
		char header[48];
		std::size_t headerLength = Death::formatInto(header, "Content-Length: {}\r\n\r\n", message.size());
		std::string frame;
		frame.reserve(headerLength + message.size());
		frame.append(header, headerLength);
		frame.append(message.data(), message.size());

		std::size_t sent = 0;
		TimeStamp started = TimeStamp::Now();
		while (sent < frame.size()) {
			auto result = ::send(_client, frame.data() + sent, std::int32_t(frame.size() - sent), SendFlags);
			if (result > 0) {
				sent += std::size_t(result);
			} else if (result < 0 && WouldBlock() && started.GetSecondsSince() < 5.0f) {
				WaitFor(_client, true, 50);
			} else {
				Disconnect();
				return;
			}
		}
	}

	void DapChannel::Disconnect()
	{
		if (_client == InvalidSocket) {
			return;
		}
		CloseSocket(_client);
		_client = InvalidSocket;
		_incoming.clear();
		LOGI("Script debugger: the editor disconnected");
	}
}

#endif
