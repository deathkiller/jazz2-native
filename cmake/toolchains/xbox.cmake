# CMake toolchain file for the original Xbox (nxdk)
#
# NXDK_DIR is the directory of nxdk (https://github.com/XboxDev/nxdk) with all its libraries built, including
# the C++ one and SDL2: make NXDK_ONLY=y NXDK_CXX=y NXDK_SDL=y. LLVM (clang, lld) is taken from PATH.
#
# This is not a wrapper of share/toolchain-nxdk.cmake, because that one declares the console as Windows. nxdk uses
# the Windows ABI and has a small part of the Windows API, but it is no Windows to the rest of the project: no wide
# characters, no shell, no Winsock, no DLLs. So WIN32 is not set here and the sources see DEATH_TARGET_XBOX instead
# of DEATH_TARGET_WINDOWS. Not to be confused with the UWP build, which runs on Xbox One and newer.

if(DEFINED ENV{NXDK_DIR})
	file(TO_CMAKE_PATH "$ENV{NXDK_DIR}" NXDK_DIR)
else()
	message(FATAL_ERROR "The environment variable NXDK_DIR needs to be defined.")
endif()

if(NOT EXISTS "${NXDK_DIR}/lib/libc++.lib" OR NOT EXISTS "${NXDK_DIR}/lib/SDL2.lib")
	message(FATAL_ERROR "Libraries of nxdk not found in \"${NXDK_DIR}/lib\", build them first (make NXDK_ONLY=y NXDK_CXX=y NXDK_SDL=y)")
endif()

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_VERSION 1)
set(CMAKE_SYSTEM_PROCESSOR i686)

set(CMAKE_C_COMPILER "clang")
set(CMAKE_CXX_COMPILER "clang++")
find_program(NXDK_LLD NAMES lld REQUIRED)
find_program(NXDK_AR NAMES llvm-ar REQUIRED)
find_program(NXDK_RANLIB NAMES llvm-ranlib REQUIRED)
set(CMAKE_AR "${NXDK_AR}" CACHE FILEPATH "Archiver")
set(CMAKE_RANLIB "${NXDK_RANLIB}" CACHE FILEPATH "Ranlib")

# There is no console to run a link test on
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(_xboxPosixDir "${CMAKE_CURRENT_LIST_DIR}/../../Sources/nCine/Backends/Xbox/Posix")
get_filename_component(_xboxPosixDir "${_xboxPosixDir}" ABSOLUTE)

# The same as in bin/nxdk-cc and bin/nxdk-cxx with these differences:
#  - The POSIX headers of this project take precedence
#  - Clang can use its builtins, otherwise even a square root or a copy of 4 bytes is a call
#  - __GNUC__ is defined and _MSC_VER is not, as Clang does everywhere but on Windows, so this is a usual build with
#    Clang to everything that tells compilers apart by them. libc++ then has to be told what it takes from _MSC_VER,
#    because the prebuilt library uses the Microsoft C++ ABI.
#  - _WIN32 is not defined for the sources, see XboxPrefix.h
set(_xboxMachDep "-target i386-pc-win32 -march=pentium3 -mfpmath=sse -nostdlib -fgnuc-version=4.2.1 -U_MSC_VER -DNXDK -DXBOX=1 -D__STDC__=1 -U__STDC_NO_THREADS__ -Wno-builtin-macro-redefined -fno-exceptions -include \"${_xboxPosixDir}/../XboxPrefix.h\"")
set(_xboxIncludes "-isystem \"${NXDK_DIR}/lib\" -isystem \"${NXDK_DIR}/lib/xboxrt/libc_extensions\" -isystem \"${NXDK_DIR}/lib/pdclib/include\" -isystem \"${NXDK_DIR}/lib/pdclib/platform/xbox/include\" -isystem \"${NXDK_DIR}/lib/winapi\" -isystem \"${NXDK_DIR}/lib/xboxrt/vcruntime\"")

set(CMAKE_C_FLAGS_INIT "${_xboxMachDep} -isystem \"${_xboxPosixDir}\" ${_xboxIncludes}")
set(CMAKE_CXX_FLAGS_INIT "${_xboxMachDep} -D_LIBCPP_MSVCRT -D_LIBCPP_ABI_FORCE_MICROSOFT -isystem \"${NXDK_DIR}/lib/libcxx/include\" -isystem \"${_xboxPosixDir}\" ${_xboxIncludes}")

# Most of the main thread runs on the stack given here, the default of 64 kB is too small for the game
set(_xboxLinkFlags "-machine:X86 -subsystem:windows -fixed -base:0x00010000 -stack:524288 -merge:.edata=.edataxb")
set(_xboxLibraries "")
foreach(_library libc++ winapi winmm xboxkrnl xboxrt pdclib nxdk_hal nxdk nxdk_usb)
	string(APPEND _xboxLibraries " \"${NXDK_DIR}/lib/${_library}.lib\"")
endforeach()
# Mounts the directory of the executable as "D:" before anything else runs
string(APPEND _xboxLibraries " \"${NXDK_DIR}/lib/nxdk_automount_d.lib\" -include:_automount_d_drive")

set(CMAKE_C_STANDARD_LIBRARIES "${_xboxLibraries}")
set(CMAKE_CXX_STANDARD_LIBRARIES "${_xboxLibraries}")
set(CMAKE_C_LINK_EXECUTABLE "\"${NXDK_LLD}\" -flavor link ${_xboxLinkFlags} <LINK_FLAGS> <OBJECTS> -out:<TARGET> <LINK_LIBRARIES>")
set(CMAKE_CXX_LINK_EXECUTABLE "${CMAKE_C_LINK_EXECUTABLE}")

set(CMAKE_STATIC_LIBRARY_PREFIX "")
set(CMAKE_STATIC_LIBRARY_SUFFIX ".lib")
set(CMAKE_FIND_LIBRARY_PREFIXES "")
set(CMAKE_FIND_LIBRARY_SUFFIXES ".lib")

set(CMAKE_FIND_ROOT_PATH "${NXDK_DIR}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# The libraries of nxdk are not where the find modules look
set(SDL2_INCLUDE_DIR "${NXDK_DIR}/lib/sdl/SDL2/include" CACHE PATH "SDL2 include directory")
set(SDL2_LIBRARY_TEMP "${NXDK_DIR}/lib/SDL2.lib" CACHE FILEPATH "SDL2 library")
set(SDL2MAIN_LIBRARY "" CACHE FILEPATH "SDL2main library")
set(ZLIB_INCLUDE_DIR "${NXDK_DIR}/lib/zlib/zlib" CACHE PATH "zlib include directory")

# FindThreads (used by FindSDL2) can't tell by a compile test alone, there is no such library to link
set(CMAKE_HAVE_LIBC_PTHREAD TRUE CACHE INTERNAL "")

set(PLATFORM_XBOX TRUE)
