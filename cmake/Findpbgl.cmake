include(ncine_helpers)

# pbgl, a fixed-function OpenGL on top of pbkit, the push buffer library of nxdk. Nothing packages it, so it's
# always built from source, pinned by hash.
if(NOT TARGET Pbgl)
	set(PBGL_COMMIT "017ab17c4530bf3e2ad446a50de9b18ea6011548")
	set(PBGL_URL "https://github.com/fgsfdsfgs/pbgl/archive/${PBGL_COMMIT}.tar.gz")
	message(STATUS "Downloading dependencies from \"${PBGL_URL}\"...")

	include(FetchContent)
	FetchContent_Declare(
		PbglGit
		DOWNLOAD_EXTRACT_TIMESTAMP TRUE
		URL ${PBGL_URL}
		URL_HASH SHA256=37ac723331a21e29fc3e9f129b876083ef1c65f8c5956e2975586f3d58b1ee67
		# Only populates the sources, see "Findlibxmp.cmake"
		SOURCE_SUBDIR do-not-configure-upstream
	)
	FetchContent_MakeAvailable(PbglGit)

	set(PBGL_DIR "${pbglgit_SOURCE_DIR}")
	ncine_add_dependency(Pbgl STATIC)
	set_target_properties(Pbgl PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${PBGL_DIR}/include")
	target_compile_definitions(Pbgl PRIVATE "XBOX" "PBGL_VERSION=0.1" "PBGL_GL_VERSION=1.2")
	# Commands go through "XboxGl.c", which hands them over to the GPU in larger blocks
	target_compile_definitions(Pbgl PRIVATE "pb_begin=XboxGlPushBegin" "pb_end=XboxGlPushEnd" "pb_busy=XboxGlPushBusy"
		"pb_finished=XboxGlPushFinished")
	file(GLOB PBGL_SOURCES "${PBGL_DIR}/src/*.c")
	ncine_assign_source_group(PATH_PREFIX ${PBGL_DIR} FILES ${PBGL_SOURCES} SKIP_EXTERNAL)
	target_sources(Pbgl PRIVATE ${PBGL_SOURCES})
	target_include_directories(Pbgl PRIVATE "${PBGL_DIR}/include" "${PBGL_DIR}/src")
	target_link_libraries(Pbgl PUBLIC "${NXDK_DIR}/lib/pbkit.lib")

	set(PBGL_FOUND TRUE)
endif()
