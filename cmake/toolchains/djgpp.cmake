# CMake toolchain file for MS-DOS (32-bit protected mode, DJGPP)
#
# Uses a DJGPP cross-compiler (https://github.com/andrewwutw/build-djgpp, prebuilt for Windows, Linux and macOS).
# DJGPP_INST is the toolchain prefix (the directory holding bin/i586-pc-msdosdjgpp-gcc), DJGPP_DEPS the prefix
# of cross-compiled dependencies (zlib, which the toolchain doesn't ship), see Docs/Dos.dox.

if(DEFINED ENV{DJGPP_INST})
	file(TO_CMAKE_PATH "$ENV{DJGPP_INST}" DJGPP_INST)
else()
	message(FATAL_ERROR "The environment variable DJGPP_INST needs to be defined.")
endif()

if(CMAKE_HOST_WIN32)
	set(_djgppExe ".exe")
else()
	set(_djgppExe "")
endif()

if(NOT EXISTS "${DJGPP_INST}/bin/i586-pc-msdosdjgpp-gcc${_djgppExe}")
	message(FATAL_ERROR "i586-pc-msdosdjgpp-gcc not found at \"${DJGPP_INST}\" (unpack a release from https://github.com/andrewwutw/build-djgpp/releases)")
endif()

set(ENV{DJGPP_INST} "${DJGPP_INST}")

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_VERSION 1)
set(CMAKE_SYSTEM_PROCESSOR i586)

set(CMAKE_C_COMPILER "${DJGPP_INST}/bin/i586-pc-msdosdjgpp-gcc${_djgppExe}")
set(CMAKE_CXX_COMPILER "${DJGPP_INST}/bin/i586-pc-msdosdjgpp-g++${_djgppExe}")
set(CMAKE_ASM_COMPILER "${DJGPP_INST}/bin/i586-pc-msdosdjgpp-gcc${_djgppExe}")
set(CMAKE_AR "${DJGPP_INST}/bin/i586-pc-msdosdjgpp-ar${_djgppExe}" CACHE FILEPATH "Archiver")
set(CMAKE_RANLIB "${DJGPP_INST}/bin/i586-pc-msdosdjgpp-ranlib${_djgppExe}" CACHE FILEPATH "Ranlib")
set(CMAKE_STRIP "${DJGPP_INST}/bin/i586-pc-msdosdjgpp-strip${_djgppExe}" CACHE FILEPATH "Strip")
set(CMAKE_OBJCOPY "${DJGPP_INST}/bin/i586-pc-msdosdjgpp-objcopy${_djgppExe}" CACHE FILEPATH "Objcopy")

# There is no DOS host to run a link test on
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# DJGPP predefines the Unix macros, which would select the Linux/BSD paths (pthreads, mmap, futexes)
set(_djgppMachDep "-march=pentium -Uunix -U__unix -U__unix__ -fno-exceptions")

set(CMAKE_C_FLAGS_INIT "${_djgppMachDep}")
# The force-included header restores the C99 maths set libstdc++ was configured without, as on PS3 and Amiga
set(CMAKE_CXX_FLAGS_INIT "${_djgppMachDep} -include \"${CMAKE_CURRENT_LIST_DIR}/djgpp-libstdc++-c99.h\"")

set(CMAKE_FIND_ROOT_PATH "${DJGPP_INST}" "${DJGPP_INST}/i586-pc-msdosdjgpp")
if(DEFINED ENV{DJGPP_DEPS})
	file(TO_CMAKE_PATH "$ENV{DJGPP_DEPS}" DJGPP_DEPS)
	list(APPEND CMAKE_FIND_ROOT_PATH "${DJGPP_DEPS}")
endif()
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(CMAKE_SYSTEM_PREFIX_PATH ${CMAKE_FIND_ROOT_PATH})

set(PLATFORM_DOS TRUE)
