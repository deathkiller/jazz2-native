#include "AppConfiguration.h"
#include "../Main.h"

#include <Containers/StringConcatenable.h>
#include <IO/FileSystem.h>
#include <Utf8.h>

using namespace Death::Containers::Literals;
using namespace Death::IO;

namespace nCine
{
	AppConfiguration::AppConfiguration()
		:
		Resolution(0, 0),
		WindowPosition(WindowPositionIgnore, WindowPositionIgnore),
		FrameLimit(0),
		FrameTimerLogInterval(5.0f),
		Fullscreen(false),
		Resizable(true),
		WindowScaling(true),
		UseBufferMapping(false),
		UseBufferStorage(true),
		// Build-time override, 0 lets the rendering device decide (see IntValues::MaxBatchSize)
#if defined(WITH_FIXED_BATCH_SIZE) && WITH_FIXED_BATCH_SIZE > 0
		FixedBatchSize(WITH_FIXED_BATCH_SIZE),
#else
		FixedBatchSize(0),
#endif
		// Large enough to draw a whole tile layer at once at any resolution. Consoles draw fewer quads and are short
		// on memory, so they use smaller buffers (the ES2 profile is PS Vita).
#if !defined(WITH_IMGUI) && (defined(WITH_RHI_RDP) || defined(WITH_RHI_GU) || defined(WITH_RHI_PVR) || \
		defined(WITH_RHI_GX) || defined(WITH_RHI_GS) || defined(WITH_RHI_PICA) || defined(WITH_RHI_SOFTWARE) || \
		defined(WITH_RHI_LEGACYGL) || defined(WITH_RHI_GXM) || defined(WITH_RHI_RSX) || defined(WITH_RHI_GX2) || defined(RHI_GL_PROFILE_ES2))
		VboSize(64 * 1024),
		IboSize(8 * 1024),
#else
		VboSize(512 * 1024),
		IboSize(128 * 1024),
#endif
		VaoPoolSize(16),
		RenderCommandPoolSize(32),
#if defined(WITH_IMGUI)
		WithDebugOverlay(false),
#endif
		WithAudio(true),
		WithGraphics(true),
		WithScenegraph(true),
		WithThreads(false),
		WithVSync(true),
		WithGlDebugContext(false),

		// Compile-time variables
#if defined(WITH_RHI_LEGACYGL)
		// Fixed-function pipeline needs a compatibility context, and version 1.3 has all the required texture combiners
		_glCoreProfile(false),
		_glForwardCompatible(false),
		_glMajorVersion(1),
		_glMinorVersion(3),
#else
		_glCoreProfile(true),
		_glForwardCompatible(true),
#	if defined(RHI_GL_PROFILE_ES2)
		// OpenGL|ES 2.0 on PS Vita: ESSL 100, no UBOs, no gl_VertexID
		_glMajorVersion(2),
		_glMinorVersion(0),
#	elif defined(RHI_GL_PROFILE_ES) || defined(DEATH_TARGET_EMSCRIPTEN)
		_glMajorVersion(3),
		_glMinorVersion(0),
#	else
		_glMajorVersion(3),
		_glMinorVersion(3),
#	endif
#endif
		_argv(nullptr)
	{
#if defined(DEATH_TARGET_ANDROID)
		GetDataPath() = "assets:/"_s;
#elif defined(DEATH_TARGET_EMSCRIPTEN)
		GetDataPath() = fs::PathSeparator;
		// WebGL 2 does not support buffer mapping
		UseBufferMapping = false;
#else
		GetDataPath() = "Content"_s + fs::PathSeparator;
#endif

#if defined(RHI_GL_PROFILE_ES2)
		// glMapBufferRange() requires ES 3.0, so glBufferSubData() is used instead
		UseBufferMapping = false;
#endif

#if defined(WITH_RHI_RDP) || defined(WITH_RHI_GU) || defined(WITH_RHI_PVR) || defined(WITH_RHI_GX) || \
		defined(WITH_RHI_GS) || defined(WITH_RHI_PICA) || defined(WITH_RHI_LEGACYGL) || defined(WITH_RHI_SOFTWARE)
		// Buffers of these backends are in ordinary memory and the CPU reads them, so mapping costs nothing. Without it,
		// all streamed data would be copied once more every frame (3.5 ms instead of 2.0 ms per commit on PSP).
		UseBufferMapping = true;
#endif

#if defined(DEATH_TARGET_UNIX) && (defined(WITH_SDL2) || defined(WITH_SDL3))
		// DPI queries are unreliable on X11 with SDL2
		WindowScaling = false;
#endif
	}

	const String& AppConfiguration::GetDataPath() const
	{
		return _dataPath;
	}

	String& AppConfiguration::GetDataPath()
	{
		return _dataPath;
	}

	const StringView AppConfiguration::GetArgv(std::size_t index) const
	{
		return _argv[index];
	}
}
