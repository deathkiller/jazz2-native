# CMake toolchain file for the Xbox 360 (Free60's libxenon)
#
# libxenon has only a Makefile with common rules ("$DEVKITXENON/rules"), so this file sets up what they do. The result
# runs directly on the hardware without the original system, so it needs a console that can start XeLL.
#
# Set DEVKITXENON in the environment, "/usr/local/xenon" is what the Docker image "free60/libxenon" uses.

if(DEFINED ENV{DEVKITXENON})
	file(TO_CMAKE_PATH "$ENV{DEVKITXENON}" DEVKITXENON)
else()
	message(FATAL_ERROR "The environment variable DEVKITXENON needs to be defined.")
endif()

if(NOT EXISTS "${DEVKITXENON}/usr/include/xenos/xenos.h")
	message(FATAL_ERROR "libxenon not found at \"${DEVKITXENON}\"")
endif()

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_VERSION 1)
set(CMAKE_SYSTEM_PROCESSOR powerpc)

set(CMAKE_C_COMPILER "${DEVKITXENON}/bin/xenon-gcc")
set(CMAKE_CXX_COMPILER "${DEVKITXENON}/bin/xenon-g++")
set(CMAKE_ASM_COMPILER "${DEVKITXENON}/bin/xenon-gcc")
set(CMAKE_AR "${DEVKITXENON}/bin/xenon-ar" CACHE FILEPATH "Archiver")
set(CMAKE_RANLIB "${DEVKITXENON}/bin/xenon-ranlib" CACHE FILEPATH "Ranlib")
set(CMAKE_STRIP "${DEVKITXENON}/bin/xenon-strip" CACHE FILEPATH "Strip")
set(CMAKE_OBJCOPY "${DEVKITXENON}/bin/xenon-objcopy" CACHE FILEPATH "Objcopy")

# The startup code is in libxenon, so CMake can't link its tests the usual way
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# The machine flags of the "rules" file. The headers in "Posix" add functions that newlib only declares or doesn't
# have at all, and they have to be found before the original ones.
#
# The compiler was made from the one for Linux and still says it's one, but there's no system at all, so the macros are
# removed. Otherwise the common code would use futexes, sockets, memory-mapped files and so on.
set(_xenonNotLinux "-U__linux__ -U__linux -Ulinux -U__gnu_linux__ -U__unix__ -U__unix -Uunix")
set(_xenonMachDep "${_xenonNotLinux} -DXENON -m32 -maltivec -fno-pic -mpowerpc64 -mhard-float -ffunction-sections -fdata-sections")
get_filename_component(_xenonPosix "${CMAKE_CURRENT_LIST_DIR}/../../Sources/nCine/Backends/Xenon/Posix" ABSOLUTE)
set(_xenonIncludes "-isystem \"${_xenonPosix}\" -isystem \"${DEVKITXENON}/usr/include\"")

set(CMAKE_C_FLAGS_INIT "${_xenonMachDep} ${_xenonIncludes}")
set(CMAKE_CXX_FLAGS_INIT "${_xenonMachDep} ${_xenonIncludes}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-m32 -maltivec -fno-pic -mpowerpc64 -mhard-float -L${DEVKITXENON}/xenon/lib/32 -L${DEVKITXENON}/usr/lib -Wl,--gc-sections -n -T \"${CMAKE_CURRENT_LIST_DIR}/xbox360.ld\"")

set(CMAKE_FIND_ROOT_PATH "${DEVKITXENON}/usr" "${DEVKITXENON}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# "libz.so" next to it is only for tools on the host
set(ZLIB_INCLUDE_DIR "${DEVKITXENON}/usr/include" CACHE PATH "zlib include directory")
set(ZLIB_LIBRARY "${DEVKITXENON}/usr/lib/libz.a" CACHE FILEPATH "zlib library")

set(PLATFORM_XBOX360 TRUE)
