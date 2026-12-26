#pragma once

// Included before everything else by cmake/toolchains/xbox.cmake. nxdk uses the Windows ABI, so Clang defines _WIN32, but
// there is only a small part of the Windows API and the sources should not see it. It can't be undefined on the command
// line, because libc++ needs it to configure itself.
#if defined(__cplusplus)
#	include <__config>
#endif
#undef _WIN32
