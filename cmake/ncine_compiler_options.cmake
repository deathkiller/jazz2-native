include(ncine_helpers)
include(CheckStructHasMember)

set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

ncine_normalize_optimizations()

target_compile_definitions(${NCINE_APP} PUBLIC "NCINE_VERSION=\"${NCINE_VERSION}\"")

string(TIMESTAMP NCINE_BUILD_YEAR "%Y") 
target_compile_definitions(${NCINE_APP} PUBLIC "NCINE_BUILD_YEAR=\"${NCINE_BUILD_YEAR}\"")

if(UNIX)
	target_compile_definitions(${NCINE_APP} PUBLIC "NCINE_INSTALL_PREFIX=\"${CMAKE_INSTALL_PREFIX}\"")
endif()

if(NCINE_OVERRIDE_CONTENT_PATH)
	message(STATUS "Using overriden `Content` path: ${NCINE_OVERRIDE_CONTENT_PATH}")
	target_compile_definitions(${NCINE_APP} PUBLIC "NCINE_OVERRIDE_CONTENT_PATH=\"${NCINE_OVERRIDE_CONTENT_PATH}\"")
elseif(NCINE_BUILD_FLATPAK)
	set(FLATPAK_CONTENT_PATH "/app/share/${NCINE_APP_NAME}/Content/") # Must be the same as in `ncine_installation.cmake`
	message(STATUS "Using custom `Content` path for Flatpak: ${FLATPAK_CONTENT_PATH}")
	target_compile_definitions(${NCINE_APP} PUBLIC "NCINE_OVERRIDE_CONTENT_PATH=\"${FLATPAK_CONTENT_PATH}\"")
elseif(NCINE_LINUX_PACKAGE)
	message(STATUS "Using custom Linux package name: ${NCINE_LINUX_PACKAGE}")
	target_compile_definitions(${NCINE_APP} PUBLIC "NCINE_LINUX_PACKAGE=\"${NCINE_LINUX_PACKAGE}\"")
	if(NCINE_PACKAGED_CONTENT_PATH)
		target_compile_definitions(${NCINE_APP} PUBLIC "NCINE_PACKAGED_CONTENT_PATH")
	endif()
endif()

set(CMAKE_REQUIRED_QUIET ON)
check_struct_has_member("struct tm" tm_gmtoff time.h DEATH_USE_GMTOFF_IN_TM)
set(CMAKE_REQUIRED_QUIET OFF)
if(DEATH_USE_GMTOFF_IN_TM)
	target_compile_definitions(${NCINE_APP} PUBLIC "DEATH_USE_GMTOFF_IN_TM")
endif()

if(NCINE_PROFILING)
	target_compile_definitions(${NCINE_APP} PUBLIC "NCINE_PROFILING")
	message(STATUS "Runtime profiling is enabled")
endif()

if(NCINE_WITH_FIXED_BATCH_SIZE)
	target_compile_definitions(${NCINE_APP} PUBLIC "WITH_FIXED_BATCH_SIZE=${NCINE_WITH_FIXED_BATCH_SIZE}")
	message(STATUS "Specified custom fixed batch size: ${NCINE_WITH_FIXED_BATCH_SIZE}")
endif()
if(NCINE_INPUT_DEBUGGING)
	target_compile_definitions(${NCINE_APP} PUBLIC "NCINE_INPUT_DEBUGGING")
	message(STATUS "Input debugging is enabled")
endif()

if(WIN32)
	# Enable Win32 executable
	if(NOT DEDICATED_SERVER)
		set_target_properties(${NCINE_APP} PROPERTIES WIN32_EXECUTABLE TRUE)
	endif()
	
	if(WINDOWS_PHONE OR WINDOWS_STORE)
		target_link_libraries(${NCINE_APP} PRIVATE WindowsApp.lib rpcrt4.lib onecoreuap.lib)

		set_target_properties(${NCINE_APP} PROPERTIES VS_WINDOWS_TARGET_PLATFORM_MIN_VERSION "10.0.18362.0")
		set_target_properties(${NCINE_APP} PROPERTIES VS_GLOBAL_MinimalCoreWin "true")
		set_target_properties(${NCINE_APP} PROPERTIES VS_GLOBAL_AppxBundle "Always")
		set_target_properties(${NCINE_APP} PROPERTIES VS_GLOBAL_AppxBundlePlatforms "x64")
		set_target_properties(${NCINE_APP} PROPERTIES VS_GLOBAL_AppxPackageSigningTimestampDigestAlgorithm "SHA256")

		if(NCINE_UWP_CERTIFICATE_THUMBPRINT)
			message(STATUS "Signing package with certificate by thumbprint: ${NCINE_UWP_CERTIFICATE_THUMBPRINT}")
			set_target_properties(${NCINE_APP} PROPERTIES VS_GLOBAL_AppxPackageSigningEnabled "true")
			set_target_properties(${NCINE_APP} PROPERTIES VS_GLOBAL_PackageCertificateThumbprint ${NCINE_UWP_CERTIFICATE_THUMBPRINT})
		else()
			if(NOT EXISTS ${NCINE_UWP_CERTIFICATE_PATH})
				set(NCINE_UWP_CERTIFICATE_PATH "${NCINE_ROOT}/UwpCertificate.pfx")
			endif()
			if(EXISTS ${NCINE_UWP_CERTIFICATE_PATH})
				message(STATUS "Signing package with certificate: ${NCINE_UWP_CERTIFICATE_PATH}")
				set_target_properties(${NCINE_APP} PROPERTIES VS_GLOBAL_AppxPackageSigningEnabled "true")
				set_target_properties(${NCINE_APP} PROPERTIES VS_GLOBAL_PackageCertificateKeyFile ${NCINE_UWP_CERTIFICATE_PATH})
				if(NCINE_UWP_CERTIFICATE_PASSWORD)
					set_target_properties(${NCINE_APP} PROPERTIES VS_GLOBAL_PackageCertificatePassword ${NCINE_UWP_CERTIFICATE_PASSWORD})
				endif()
			endif()
		endif()
	else()
		# Override output executable name
		if(DEDICATED_SERVER)
			set_target_properties(${NCINE_APP} PROPERTIES OUTPUT_NAME "Jazz2.Server")
		else()
			set_target_properties(${NCINE_APP} PROPERTIES OUTPUT_NAME "Jazz2")
		endif()
		
		# Link to WinMM for high-precision timers and Windows HTTP library, and to BCrypt for random data of keys
		target_link_libraries(${NCINE_APP} PRIVATE winmm bcrypt)
		
		# VC-LTL (when found) is imported into every target by `ncine_apply_compiler_options()`
	endif()
endif()

if(EMSCRIPTEN)
	# Emscripten requires RTTI for `emscripten::val` used in `EmscriptenFileStream`
	ncine_apply_compiler_options(${NCINE_APP})

	set(EMSCRIPTEN_LINKER_OPTIONS
		"SHELL:-s WASM=1"
		"SHELL:-s ASYNCIFY=1"
		"SHELL:-s ASYNCIFY_STACK_SIZE=16384" # 16 KB
		"SHELL:-s DISABLE_EXCEPTION_CATCHING=1"
		"SHELL:-s MIN_WEBGL_VERSION=2"
		"SHELL:-s ALLOW_MEMORY_GROWTH=1"
		"SHELL:-s STACK_SIZE=131072" # 128 KB
		"SHELL:-s MALLOC='emmalloc'"
		"SHELL:-s LZ4=1"
		"SHELL:--bind")

	set(EMSCRIPTEN_LINKER_OPTIONS_DEBUG
		#"SHELL:-s SAFE_HEAP=1"
		"SHELL:-s SAFE_HEAP_LOG=1"
		"SHELL:-s STACK_OVERFLOW_CHECK=2"
		"SHELL:-s GL_ASSERTIONS=1"
		#"SHELL:-s DEMANGLE_SUPPORT=1" # No longer supported
		"SHELL:--profiling-funcs")

	string(FIND ${CMAKE_CXX_COMPILER} "fastcomp" EMSCRIPTEN_FASTCOMP_POS)
	if(EMSCRIPTEN_FASTCOMP_POS GREATER -1)
		list(APPEND EMSCRIPTEN_LINKER_OPTIONS "SHELL:-s BINARYEN_TRAP_MODE=clamp")
	else()
		list(APPEND EMSCRIPTEN_LINKER_OPTIONS "SHELL:-mnontrapping-fptoint")
	endif()

	if(DEATH_DEBUG)
		list(APPEND EMSCRIPTEN_LINKER_OPTIONS "SHELL:-s ASSERTIONS=1")
	else()
		list(APPEND EMSCRIPTEN_LINKER_OPTIONS_DEBUG "SHELL:-s ASSERTIONS=1")
	endif()
	
	# Include all files in specified directory
	list(APPEND EMSCRIPTEN_LINKER_OPTIONS "SHELL:--preload-file ${NCINE_CONTENT_DIR}@Content/")

	target_link_options(${NCINE_APP} PUBLIC ${EMSCRIPTEN_LINKER_OPTIONS})
	target_link_options(${NCINE_APP} PUBLIC "$<$<CONFIG:Debug>:${EMSCRIPTEN_LINKER_OPTIONS_DEBUG}>")

	if(Threads_FOUND)
		target_link_libraries(${NCINE_APP} PUBLIC Threads::Threads)
	endif()

	if(OPENGL_FOUND)
		target_link_libraries(${NCINE_APP} PUBLIC OpenGL::GL)
	endif()

	if(GLFW_FOUND)
		target_link_libraries(${NCINE_APP} PUBLIC GLFW::GLFW)
	endif()

	if(SDL2_FOUND)
		target_link_libraries(${NCINE_APP} PUBLIC SDL2::SDL2)
	endif()

	if(PNG_FOUND)
		target_link_libraries(${NCINE_APP} PUBLIC PNG::PNG)
	endif()

	if(VORBIS_FOUND)
		target_link_libraries(${NCINE_APP} PUBLIC Vorbis::Vorbisfile)
	endif()
	
	target_link_libraries(${NCINE_APP} PUBLIC idbfs.js)
	target_link_libraries(${NCINE_APP} PUBLIC websocket.js)
else()
	# Build it without RTTI to reduce binary size and improve performance
	ncine_apply_compiler_options(${NCINE_APP} DISABLE_RTTI)
endif()

if(MSVC)
	if(NCINE_WITH_TRACY)
		target_link_options(${NCINE_APP} PRIVATE $<$<CONFIG:Release>:/DEBUG>)
	endif()
else() # GCC and LLVM
	if(NCINE_DYNAMIC_LIBRARY)
		target_compile_options(${NCINE_APP} PRIVATE -fvisibility=hidden -fvisibility-inlines-hidden)
	endif()
	
	# Dead-code stripping. Both halves are needed: the compile options only put each function and datum in
	# a section of its own, and nothing is discarded without "--gc-sections" at link time. Vita only - the
	# PSP links fine and then fails in psp-fixup-imports with "no nid section found", because the SDK
	# resolves firmware imports from a section the collector sees unreferenced and discards. Another
	# console needs the same end-to-end check; a clean link is not evidence.
	if(VITA)
		target_compile_options(${NCINE_APP} PRIVATE $<$<CONFIG:Release>:-ffunction-sections -fdata-sections>)
		target_link_options(${NCINE_APP} PRIVATE $<$<CONFIG:Release>:-Wl,--gc-sections>)
	endif()
	
	# _mm_clflushopt also requires "-mclflushopt" option on GCC/clang
	#if(CMAKE_OSX_ARCHITECTURES)
	#	set(CPU_ARCH "${CMAKE_OSX_ARCHITECTURES}")
	#else()
	#	set(CPU_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
	#endif()
	#if ("${CPU_ARCH}" STREQUAL "x86_64")
	#	target_compile_options(${NCINE_APP} PRIVATE -mclflushopt)
	#endif()
	
	# Split debug symbols from the binary on Linux
	if(DEATH_DEBUG_SYMBOLS AND UNIX AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
		set(_compressDebugSections "")
		if(("${CMAKE_CXX_COMPILER_ID}" STREQUAL "GNU" AND NOT CMAKE_CXX_COMPILER_VERSION VERSION_LESS 5.1.0) OR
		   ("${CMAKE_CXX_COMPILER_ID}" STREQUAL "Clang" AND NOT CMAKE_CXX_COMPILER_VERSION VERSION_LESS 5.0.0))
			set(_compressDebugSections "--compress-debug-sections=zlib")
		endif()

		# `$<TARGET_FILE:>` rather than a path assembled from the output directory and the target name, which
		# is not the resulting file at all when the target is a shared library. `--add-gnu-debuglink` records
		# only the base name of what it is given, so it can be passed the full path as well.
		set(_debugSymbolsFile "$<TARGET_FILE_DIR:${NCINE_APP}>/$<TARGET_FILE_BASE_NAME:${NCINE_APP}>.pdb")
		add_custom_command(TARGET ${NCINE_APP} POST_BUILD
			COMMAND ${CMAKE_OBJCOPY} --only-keep-debug ${_compressDebugSections} "$<TARGET_FILE:${NCINE_APP}>" "${_debugSymbolsFile}"
			COMMAND ${CMAKE_OBJCOPY} --strip-debug --strip-unneeded "$<TARGET_FILE:${NCINE_APP}>"
			COMMAND ${CMAKE_OBJCOPY} --add-gnu-debuglink="${_debugSymbolsFile}" "$<TARGET_FILE:${NCINE_APP}>"
			COMMENT "Splitting symbols and generating debug info"
		)

		# Everything downstream of this has to know that the symbols live in a separate file now: it must be
		# packaged next to the binary, and nothing may strip the binary again afterwards, because
		# `strip --strip-all` also drops the ".gnu_debuglink" section that ties the two together (it is not
		# an allocated section). See "ncine_strip_binaries.cmake" and "ncine_installation.cmake".
		set(NCINE_DEBUG_SYMBOLS_FILE "${_debugSymbolsFile}")
	endif()

	if(NCINE_WITH_TRACY)
		target_compile_options(${NCINE_APP} PRIVATE $<$<CONFIG:Release>:-g -fno-omit-frame-pointer>)
		# Don't add `-rdynamic` on GCC/MinGW
		if(NOT ("${CMAKE_CXX_COMPILER_ID}" STREQUAL "GNU" AND (MINGW OR MSYS)))
			target_compile_options(${NCINE_APP} PRIVATE $<$<CONFIG:Release>:-rdynamic>)
		endif()
		
		if(MINGW OR MSYS)
			target_link_libraries(${NCINE_APP} PRIVATE dbghelp)
		elseif(NOT ANDROID AND NOT APPLE)
			target_link_libraries(${NCINE_APP} PRIVATE dl)
		endif()
	endif()
endif()
