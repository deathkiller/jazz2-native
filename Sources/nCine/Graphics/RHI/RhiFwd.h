#pragma once

#include "RhiTypes.h"

#include <cstdint>

// Exactly one RHI backend is compiled into a binary. If the build defines no `WITH_RHI_*` macro, the OpenGL family
// (OpenGL 3.3 core / OpenGL ES 3.0 / WebGL 2 / ANGLE) is used.
#if !defined(WITH_RHI_GL) && !defined(WITH_RHI_D3D11) && !defined(WITH_RHI_VULKAN) && !defined(WITH_RHI_METAL) && \
		!defined(WITH_RHI_SOFTWARE) && !defined(WITH_RHI_GX) && !defined(WITH_RHI_PICA) && !defined(WITH_RHI_PVR) && \
		!defined(WITH_RHI_GU) && !defined(WITH_RHI_GS) && !defined(WITH_RHI_RDP) && \
		!defined(WITH_RHI_GXM) && !defined(WITH_RHI_RSX) && !defined(WITH_RHI_GX2) && !defined(WITH_RHI_LEGACYGL)
#	define WITH_RHI_GL
#endif

// Each backend below defines the flags that apply to it, and pipeline code guarded by a flag compiles only when it is
// defined. There are two tiers:
//  - Shader tier: runs the full bloom / lighting / combine / rescale chain (see `RHI_CAP_POSTPROCESSING` at the end)
//  - Direct tier: has no usable programmable shaders, so the scene is drawn straight to the screen at the logical
//    resolution and the device's lighting hook composites a lightmap computed on the CPU
//
// `RHI_CAP_SHADERS` - programmable shaders fast enough for full-screen post-processing.
//
// `RHI_CAP_FRAMEBUFFERS` - off-screen render targets. The direct tier needs them for textured backgrounds.
//
// `RHI_CAP_HEAVY_RESCALE_SHADERS` - the CleanEdge, SABR and Monochrome rescale filters are available. A backend that
// compiles its shaders offline for a fixed profile may lack them, the menu then leaves those modes out.
//
// `RHI_CAP_TRANSPARENT_RENDER_TARGETS` - render targets keep alpha (one bit is enough), so whatever a pass leaves
// undrawn stays see-through when the target is drawn over the scene. Without it, such a pass is drawn directly onto
// the scene. The whole shader tier has it (the HUD overlay layer needs it), but some of the direct tier uses RGB565.
//
// `RHI_CAP_BATCHING` - sprites sharing a material can be merged into one draw, with per-instance data indexed in
// a uniform block. Without it, `RenderResources::GetBatchedShader()` reports no batched shaders and `RenderBatcher`
// collects nothing, which is still correct, just more draws. It is known at build time, so it is not a part of
// `IRhiCapabilities`.
//
// `RHI_CAP_AUXILIARY_SWAPCHAINS` - the device can show a texture in another window through
// `CreateAuxiliarySwapchain()`, `ResizeAuxiliarySwapchain()`, `PresentAuxiliaryTexture()` and
// `DestroyAuxiliarySwapchain()` (see `RHI::AuxiliarySwapchainDesc`).
//
// `RHI_CAP_PALETTED_TEXTURES` - the hardware resolves R8 textures of palette indices through the palette under every
// effect, so indexed images can be uploaded as they are. Otherwise, they are expanded to colors first.
//
// `RHI_CAP_STREAMING_TEXTURES` - the CPU can write texture storage in place, so content regenerated every frame
// (the cinematics) needs no intermediate buffer.
//
// `RHI_LIGHTING_DARKEN_ONLY` - the CPU lightmap can only darken the scene, because its factors are clamped to 1.
// A lightmap at the full ambient level then changes no pixel, so the compositor can skip it.
//
// `RHI_LIGHTING_LIT_SPANS` - the device wants to know which span of every lightmap row the lights reached, passed
// through `SetPendingLightmapSpans()`. Everything outside holds the ambient level. A device that keeps its converted
// lightmap between frames doesn't have to convert texels that were outside in the previous frame as well.
//
// `RHI_LIGHTING_FIXED_POINT` - the CPU lightmap has 64-bit integers for texels instead of pairs of floats, with the first
// channel in the upper half and the second in the lower half, each with 24 fractional bits.
//
// `RHI_CAMERA_UNIFORMS_IN_PLACE` - the device reads the camera matrices directly from the shared buffer when it draws,
// so they are never committed to the programs (see `RenderResources::UpdateCameraUniforms()`).
//
// `RHI_HOST_VERTICES_IN_PLACE` - the device reads the vertices of a draw directly from the host memory they were set from,
// so they are never copied to the common vertex buffer (see `Geometry::SetHostVertexPointer()`).
//
// `RHI_RENDER_TARGETS_BOTTOM_UP` - render targets store the row at clip-space y = -1 first (OpenGL only).
//
// Every backend renders TOP-DOWN, onto the screen and into render targets alike: clip-space y = +1 is the top edge,
// the first row of a render target is the top one (sampled at v = 0, the same as in uploaded images), and viewport
// and scissor rectangles are counted from the top-left corner. Cameras are therefore always Y-down. To achieve this
// with `RHI_RENDER_TARGETS_BOTTOM_UP`, the engine flips clip-space Y of passes into render targets (see
// `RenderResources::UpdateCameraUniforms()`), and OpenGL also converts viewport and scissor rectangles of passes onto
// the screen (see `GLDevice::SetViewport()`).

#if defined(WITH_RHI_GL)

// OpenGL family, shader tier. Its window-space origin is the bottom-left corner.
#define RHI_CAP_SHADERS
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_HEAVY_RESCALE_SHADERS
#define RHI_CAP_TRANSPARENT_RENDER_TARGETS
#define RHI_RENDER_TARGETS_BOTTOM_UP
#if !defined(RHI_GL_PROFILE_ES2)
// ES2 has no uniform buffers, and batched shaders aren't even valid in ESSL 100 ("uint aMeshIndex" attribute)
#	define RHI_CAP_BATCHING
#endif
// Uses a context that shares objects with the main one, which can't be relied on in OpenGL|ES and WebGL
#if !defined(RHI_GL_PROFILE_ES)
#	define RHI_CAP_AUXILIARY_SWAPCHAINS
#endif

namespace nCine::RHI::GL
{
	class GLDevice;
	class GLTexture;
	class GLBufferObject;
	class GLShader;
	class GLShaderProgram;
	class GLShaderUniforms;
	class GLShaderUniformBlocks;
	class GLUniform;
	class GLUniformBlock;
	class GLUniformCache;
	class GLUniformBlockCache;
	class GLAttribute;
	class GLFramebuffer;
	class GLRenderbuffer;
	class GLRenderTarget;
	class GLVertexArrayObject;
	class GLVertexFormat;
	class GLRhiCapabilities;
	class GLDebug;
}

namespace nCine::RHI
{
	// Backend-neutral names used by the render pipeline, every backend has to provide the same set with the same
	// interface. They are only forward-declared here, include `Rhi.h` for the definitions.
	using Device = RHI::GL::GLDevice;
	using Texture = RHI::GL::GLTexture;
	using Buffer = RHI::GL::GLBufferObject;
	using Shader = RHI::GL::GLShader;
	using ShaderProgram = RHI::GL::GLShaderProgram;
	using ShaderUniforms = RHI::GL::GLShaderUniforms;
	using ShaderUniformBlocks = RHI::GL::GLShaderUniformBlocks;
	using Uniform = RHI::GL::GLUniform;
	using UniformBlock = RHI::GL::GLUniformBlock;
	using UniformCache = RHI::GL::GLUniformCache;
	using UniformBlockCache = RHI::GL::GLUniformBlockCache;
	using Attribute = RHI::GL::GLAttribute;
	using Framebuffer = RHI::GL::GLFramebuffer;
	using Renderbuffer = RHI::GL::GLRenderbuffer;
	using RenderTarget = RHI::GL::GLRenderTarget;
	using VertexArray = RHI::GL::GLVertexArrayObject;
	using VertexFormat = RHI::GL::GLVertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::GL::GLRhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::GL::GLDebug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_SOFTWARE)

// Software renderer, direct tier. `RHI_CAP_SHADERS` is left out on purpose: its "shaders" are effects transpiled for
// the CPU, too slow for full-screen passes. Render targets are RGBA8, so they keep alpha.
//
// `RHI_LIGHTING_LIT_SPANS` has a different use here: if the ambient level changes no pixel, the combine looks only at
// the texels inside the spans.
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_BATCHING
#define RHI_CAP_TRANSPARENT_RENDER_TARGETS
#define RHI_LIGHTING_LIT_SPANS

namespace nCine::RHI::Software
{
	class SwDevice;
	class SwTexture;
	class SwBuffer;
	class SwShader;
	class SwShaderProgram;
	class SwShaderUniforms;
	class SwShaderUniformBlocks;
	class SwUniform;
	class SwUniformBlock;
	class SwUniformCache;
	class SwUniformBlockCache;
	class SwAttribute;
	class SwFramebuffer;
	class SwRenderbuffer;
	class SwRenderTarget;
	class SwVertexArray;
	class SwVertexFormat;
	class SwRhiCapabilities;
	class SwDebug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::Software::SwDevice;
	using Texture = RHI::Software::SwTexture;
	using Buffer = RHI::Software::SwBuffer;
	using Shader = RHI::Software::SwShader;
	using ShaderProgram = RHI::Software::SwShaderProgram;
	using ShaderUniforms = RHI::Software::SwShaderUniforms;
	using ShaderUniformBlocks = RHI::Software::SwShaderUniformBlocks;
	using Uniform = RHI::Software::SwUniform;
	using UniformBlock = RHI::Software::SwUniformBlock;
	using UniformCache = RHI::Software::SwUniformCache;
	using UniformBlockCache = RHI::Software::SwUniformBlockCache;
	using Attribute = RHI::Software::SwAttribute;
	using Framebuffer = RHI::Software::SwFramebuffer;
	using Renderbuffer = RHI::Software::SwRenderbuffer;
	using RenderTarget = RHI::Software::SwRenderTarget;
	using VertexArray = RHI::Software::SwVertexArray;
	using VertexFormat = RHI::Software::SwVertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::Software::SwRhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::Software::SwDebug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_GX)

// Nintendo GameCube/Wii ("Flipper"/"Hollywood"), fixed-function, direct tier. Render targets are EFB copies.
//
// `RHI_CAP_PALETTED_TEXTURES` is not defined yet: the hardware has such a format (CI8), but the backend reads it
// through the palette only when the effect asks for it.
//
// `RHI_LIGHTING_DARKEN_ONLY`: RGBA8 factors are clamped to 255 (exactly 1) and blended as dst * src.
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_BATCHING
#define RHI_LIGHTING_DARKEN_ONLY

namespace nCine::RHI::GX
{
	class GxDevice;
	class GxTexture;
	class GxBuffer;
	class GxShader;
	class GxShaderProgram;
	class GxShaderUniforms;
	class GxShaderUniformBlocks;
	class GxUniform;
	class GxUniformBlock;
	class GxUniformCache;
	class GxUniformBlockCache;
	class GxAttribute;
	class GxFramebuffer;
	class GxRenderbuffer;
	class GxRenderTarget;
	class GxVertexArray;
	class GxVertexFormat;
	class GxRhiCapabilities;
	class GxDebug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::GX::GxDevice;
	using Texture = RHI::GX::GxTexture;
	using Buffer = RHI::GX::GxBuffer;
	using Shader = RHI::GX::GxShader;
	using ShaderProgram = RHI::GX::GxShaderProgram;
	using ShaderUniforms = RHI::GX::GxShaderUniforms;
	using ShaderUniformBlocks = RHI::GX::GxShaderUniformBlocks;
	using Uniform = RHI::GX::GxUniform;
	using UniformBlock = RHI::GX::GxUniformBlock;
	using UniformCache = RHI::GX::GxUniformCache;
	using UniformBlockCache = RHI::GX::GxUniformBlockCache;
	using Attribute = RHI::GX::GxAttribute;
	using Framebuffer = RHI::GX::GxFramebuffer;
	using Renderbuffer = RHI::GX::GxRenderbuffer;
	using RenderTarget = RHI::GX::GxRenderTarget;
	using VertexArray = RHI::GX::GxVertexArray;
	using VertexFormat = RHI::GX::GxVertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::GX::GxRhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::GX::GxDebug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_PICA)

// Nintendo 3DS ("PICA200" via citro3d), fixed-function, direct tier. The fragment stage is six texture combiners, and
// the programmable vertex shader is only a passthrough. The GPU can render into any tiled color buffer in memory.
//
// `RHI_CAP_PALETTED_TEXTURES` is not defined: there is no color lookup table, so palette indices are converted to
// colors on the CPU.
//
// `RHI_CAP_STREAMING_TEXTURES` is not defined: only tiled textures can be sampled (8x8 blocks in Morton order), so
// there is no linear storage to write to and `PicaTexture::MapStreamingTexels()` always fails. Cinematics are tiled
// during upload instead, which takes well under 1 ms for a 320x200 frame.
//
// `RHI_LIGHTING_DARKEN_ONLY`: RGBA4 factors are clamped to 15 (exactly 1) and the scene is multiplied by them.
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_BATCHING
#define RHI_LIGHTING_DARKEN_ONLY

namespace nCine::RHI::PICA
{
	class PicaDevice;
	class PicaTexture;
	class PicaBuffer;
	class PicaShader;
	class PicaShaderProgram;
	class PicaShaderUniforms;
	class PicaShaderUniformBlocks;
	class PicaUniform;
	class PicaUniformBlock;
	class PicaUniformCache;
	class PicaUniformBlockCache;
	class PicaAttribute;
	class PicaFramebuffer;
	class PicaRenderbuffer;
	class PicaRenderTarget;
	class PicaVertexArray;
	class PicaVertexFormat;
	class PicaRhiCapabilities;
	class PicaDebug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::PICA::PicaDevice;
	using Texture = RHI::PICA::PicaTexture;
	using Buffer = RHI::PICA::PicaBuffer;
	using Shader = RHI::PICA::PicaShader;
	using ShaderProgram = RHI::PICA::PicaShaderProgram;
	using ShaderUniforms = RHI::PICA::PicaShaderUniforms;
	using ShaderUniformBlocks = RHI::PICA::PicaShaderUniformBlocks;
	using Uniform = RHI::PICA::PicaUniform;
	using UniformBlock = RHI::PICA::PicaUniformBlock;
	using UniformCache = RHI::PICA::PicaUniformCache;
	using UniformBlockCache = RHI::PICA::PicaUniformBlockCache;
	using Attribute = RHI::PICA::PicaAttribute;
	using Framebuffer = RHI::PICA::PicaFramebuffer;
	using Renderbuffer = RHI::PICA::PicaRenderbuffer;
	using RenderTarget = RHI::PICA::PicaRenderTarget;
	using VertexArray = RHI::PICA::PicaVertexArray;
	using VertexFormat = RHI::PICA::PicaVertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::PICA::PicaRhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::PICA::PicaDebug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_PVR)

// Sega Dreamcast ("PowerVR CLX2" via KallistiOS), fixed-function, direct tier. The tile accelerator can render a
// scene into a texture, resolves palettes as a part of the texture read, and reads textures from addressable VRAM.
//
// `RHI_LIGHTING_DARKEN_ONLY`: ARGB4444 factors are clamped to 1. The brightening that the shader path adds around
// lights can't be shown.
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_PALETTED_TEXTURES
#define RHI_CAP_STREAMING_TEXTURES
#define RHI_CAP_BATCHING
#define RHI_LIGHTING_DARKEN_ONLY
#define RHI_LIGHTING_LIT_SPANS

namespace nCine::RHI::PVR
{
	class PvrDevice;
	class PvrTexture;
	class PvrBuffer;
	class PvrShader;
	class PvrShaderProgram;
	class PvrShaderUniforms;
	class PvrShaderUniformBlocks;
	class PvrUniform;
	class PvrUniformBlock;
	class PvrUniformCache;
	class PvrUniformBlockCache;
	class PvrAttribute;
	class PvrFramebuffer;
	class PvrRenderbuffer;
	class PvrRenderTarget;
	class PvrVertexArray;
	class PvrVertexFormat;
	class PvrRhiCapabilities;
	class PvrDebug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::PVR::PvrDevice;
	using Texture = RHI::PVR::PvrTexture;
	using Buffer = RHI::PVR::PvrBuffer;
	using Shader = RHI::PVR::PvrShader;
	using ShaderProgram = RHI::PVR::PvrShaderProgram;
	using ShaderUniforms = RHI::PVR::PvrShaderUniforms;
	using ShaderUniformBlocks = RHI::PVR::PvrShaderUniformBlocks;
	using Uniform = RHI::PVR::PvrUniform;
	using UniformBlock = RHI::PVR::PvrUniformBlock;
	using UniformCache = RHI::PVR::PvrUniformCache;
	using UniformBlockCache = RHI::PVR::PvrUniformBlockCache;
	using Attribute = RHI::PVR::PvrAttribute;
	using Framebuffer = RHI::PVR::PvrFramebuffer;
	using Renderbuffer = RHI::PVR::PvrRenderbuffer;
	using RenderTarget = RHI::PVR::PvrRenderTarget;
	using VertexArray = RHI::PVR::PvrVertexArray;
	using VertexFormat = RHI::PVR::PvrVertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::PVR::PvrRhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::PVR::PvrDebug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_GU)

// PlayStation Portable ("Allegrex GE" via PSPSDK), fixed-function, direct tier. The render target is just a pointer
// passed to `sceGuDrawBufferList()`, so any 16/32-bit surface in memory can be used.
//
// `RHI_CAP_PALETTED_TEXTURES`: resolved by the CLUT (`GU_PSM_T8` and `sceGuClutLoad()`).
//
// `RHI_CAP_STREAMING_TEXTURES`: textures are read from addressable memory (main RAM, or VRAM through
// `sceGeEdramGetAddr()`).
//
// `RHI_LIGHTING_DARKEN_ONLY`: 4444 factors are clamped to 15 (exactly 1).
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_PALETTED_TEXTURES
#define RHI_CAP_STREAMING_TEXTURES
#define RHI_CAP_BATCHING
#define RHI_LIGHTING_DARKEN_ONLY

namespace nCine::RHI::GU
{
	class GuDevice;
	class GuTexture;
	class GuBuffer;
	class GuShader;
	class GuShaderProgram;
	class GuShaderUniforms;
	class GuShaderUniformBlocks;
	class GuUniform;
	class GuUniformBlock;
	class GuUniformCache;
	class GuUniformBlockCache;
	class GuAttribute;
	class GuFramebuffer;
	class GuRenderbuffer;
	class GuRenderTarget;
	class GuVertexArray;
	class GuVertexFormat;
	class GuRhiCapabilities;
	class GuDebug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::GU::GuDevice;
	using Texture = RHI::GU::GuTexture;
	using Buffer = RHI::GU::GuBuffer;
	using Shader = RHI::GU::GuShader;
	using ShaderProgram = RHI::GU::GuShaderProgram;
	using ShaderUniforms = RHI::GU::GuShaderUniforms;
	using ShaderUniformBlocks = RHI::GU::GuShaderUniformBlocks;
	using Uniform = RHI::GU::GuUniform;
	using UniformBlock = RHI::GU::GuUniformBlock;
	using UniformCache = RHI::GU::GuUniformCache;
	using UniformBlockCache = RHI::GU::GuUniformBlockCache;
	using Attribute = RHI::GU::GuAttribute;
	using Framebuffer = RHI::GU::GuFramebuffer;
	using Renderbuffer = RHI::GU::GuRenderbuffer;
	using RenderTarget = RHI::GU::GuRenderTarget;
	using VertexArray = RHI::GU::GuVertexArray;
	using VertexFormat = RHI::GU::GuVertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::GU::GuRhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::GU::GuDebug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_LEGACYGL)

// Fixed-function half of OpenGL, direct tier: immediate-mode arrays, the texture environment and OpenGL 1.3
// combiners. This is what TinyGL on MorphOS implements and what is left of desktop OpenGL in a compatibility context.
// It uses the same transpiled `fixed_function` effect tables as the consoles.
//
// `RHI_CAP_FRAMEBUFFERS`: uses a framebuffer object where it works, otherwise it renders into the back buffer and
// copies the region into the texture, which needs only OpenGL 1.1 (see `RHI::LegacyGL::LegacyGlRenderTarget`).
//
// `RHI_CAP_PALETTED_TEXTURES` is not defined: drivers dropped GL_EXT_paletted_texture long ago and TinyGL never had
// it, so indexed images are converted to RGBA8 before upload.
//
// `RHI_CAP_STREAMING_TEXTURES` is not defined: textures are owned by the driver, the CPU can't write to them.
//
// `RHI_LIGHTING_DARKEN_ONLY`: RGBA8 factors are clamped to 1.
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_BATCHING
#define RHI_LIGHTING_DARKEN_ONLY

namespace nCine::RHI::LegacyGL
{
	class LegacyGlDevice;
	class LegacyGlTexture;
	class LegacyGlBuffer;
	class LegacyGlShader;
	class LegacyGlShaderProgram;
	class LegacyGlShaderUniforms;
	class LegacyGlShaderUniformBlocks;
	class LegacyGlUniform;
	class LegacyGlUniformBlock;
	class LegacyGlUniformCache;
	class LegacyGlUniformBlockCache;
	class LegacyGlAttribute;
	class LegacyGlFramebuffer;
	class LegacyGlRenderbuffer;
	class LegacyGlRenderTarget;
	class LegacyGlVertexArray;
	class LegacyGlVertexFormat;
	class LegacyGlRhiCapabilities;
	class LegacyGlDebug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::LegacyGL::LegacyGlDevice;
	using Texture = RHI::LegacyGL::LegacyGlTexture;
	using Buffer = RHI::LegacyGL::LegacyGlBuffer;
	using Shader = RHI::LegacyGL::LegacyGlShader;
	using ShaderProgram = RHI::LegacyGL::LegacyGlShaderProgram;
	using ShaderUniforms = RHI::LegacyGL::LegacyGlShaderUniforms;
	using ShaderUniformBlocks = RHI::LegacyGL::LegacyGlShaderUniformBlocks;
	using Uniform = RHI::LegacyGL::LegacyGlUniform;
	using UniformBlock = RHI::LegacyGL::LegacyGlUniformBlock;
	using UniformCache = RHI::LegacyGL::LegacyGlUniformCache;
	using UniformBlockCache = RHI::LegacyGL::LegacyGlUniformBlockCache;
	using Attribute = RHI::LegacyGL::LegacyGlAttribute;
	using Framebuffer = RHI::LegacyGL::LegacyGlFramebuffer;
	using Renderbuffer = RHI::LegacyGL::LegacyGlRenderbuffer;
	using RenderTarget = RHI::LegacyGL::LegacyGlRenderTarget;
	using VertexArray = RHI::LegacyGL::LegacyGlVertexArray;
	using VertexFormat = RHI::LegacyGL::LegacyGlVertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::LegacyGL::LegacyGlRhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::LegacyGL::LegacyGlDebug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_GS)

// PlayStation 2 ("Graphics Synthesizer" via PS2SDK), fixed-function, direct tier. It has one texture function and one
// blend equation per draw. The render target is just an address written into `FRAME.FBP`.
//
// `RHI_CAP_PALETTED_TEXTURES`: resolved by `PSMT8` and a CLUT selected per draw through `TEX0.CBP`.
//
// `RHI_CAP_STREAMING_TEXTURES` is not defined on purpose: local memory of the GS is not mapped for the CPU, every
// texel arrives through a GIF transfer. `GsTexture::MapStreamingTexels()` always fails, so callers copy the data.
//
// `RHI_LIGHTING_DARKEN_ONLY`: the lightmap is stored as the attenuation subtracted by the blend, clamped at 0.
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_PALETTED_TEXTURES
#define RHI_CAP_BATCHING
#define RHI_LIGHTING_DARKEN_ONLY

namespace nCine::RHI::GS
{
	class GsDevice;
	class GsTexture;
	class GsBuffer;
	class GsShader;
	class GsShaderProgram;
	class GsShaderUniforms;
	class GsShaderUniformBlocks;
	class GsUniform;
	class GsUniformBlock;
	class GsUniformCache;
	class GsUniformBlockCache;
	class GsAttribute;
	class GsFramebuffer;
	class GsRenderbuffer;
	class GsRenderTarget;
	class GsVertexArray;
	class GsVertexFormat;
	class GsRhiCapabilities;
	class GsDebug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::GS::GsDevice;
	using Texture = RHI::GS::GsTexture;
	using Buffer = RHI::GS::GsBuffer;
	using Shader = RHI::GS::GsShader;
	using ShaderProgram = RHI::GS::GsShaderProgram;
	using ShaderUniforms = RHI::GS::GsShaderUniforms;
	using ShaderUniformBlocks = RHI::GS::GsShaderUniformBlocks;
	using Uniform = RHI::GS::GsUniform;
	using UniformBlock = RHI::GS::GsUniformBlock;
	using UniformCache = RHI::GS::GsUniformCache;
	using UniformBlockCache = RHI::GS::GsUniformBlockCache;
	using Attribute = RHI::GS::GsAttribute;
	using Framebuffer = RHI::GS::GsFramebuffer;
	using Renderbuffer = RHI::GS::GsRenderbuffer;
	using RenderTarget = RHI::GS::GsRenderTarget;
	using VertexArray = RHI::GS::GsVertexArray;
	using VertexFormat = RHI::GS::GsVertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::GS::GsRhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::GS::GsDebug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_RDP)

// Nintendo 64 ("Reality Display Processor" via rdpq from libdragon), fixed-function, direct tier. The color combiner
// and the blender are configured per draw. Any RDRAM surface passed to `rdpq_attach()` can be a render target.
//
// `RHI_CAP_PALETTED_TEXTURES`: CI8 texels are resolved by the TLUT in the upper half of TMEM, which the device loads
// per draw from the palette texture bound by the material.
//
// `RHI_CAP_STREAMING_TEXTURES`: textures are in RDRAM, which the CPU can write to directly, only a cache writeback is
// needed. Indexed frames of the cinematics are decoded straight into the CI8 storage.
//
// `RHI_CAP_TRANSPARENT_RENDER_TARGETS`: render targets are RGBA16 with one alpha bit. The bit is really the pixel's
// coverage and every write stores it regardless of blending, so fully transparent texels have to be rejected instead
// of blended.
//
// `RHI_LIGHTING_DARKEN_ONLY`: the blender can't multiply the scene by a texel, so the lightmap stores `1 - factor`
// (factor clamped to 1) in alpha of an IA16 texture and uses alpha-over blending. The full ambient level is alpha 0,
// which the alpha compare rejects.
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_PALETTED_TEXTURES
#define RHI_CAP_STREAMING_TEXTURES
#define RHI_CAP_BATCHING
#define RHI_CAP_TRANSPARENT_RENDER_TARGETS
#define RHI_LIGHTING_DARKEN_ONLY
#define RHI_LIGHTING_FIXED_POINT
#define RHI_CAMERA_UNIFORMS_IN_PLACE
#define RHI_HOST_VERTICES_IN_PLACE

namespace nCine::RHI::RDP
{
	class RdpDevice;
	class RdpTexture;
	class RdpBuffer;
	class RdpShader;
	class RdpShaderProgram;
	class RdpShaderUniforms;
	class RdpShaderUniformBlocks;
	class RdpUniform;
	class RdpUniformBlock;
	class RdpUniformCache;
	class RdpUniformBlockCache;
	class RdpAttribute;
	class RdpFramebuffer;
	class RdpRenderbuffer;
	class RdpRenderTarget;
	class RdpVertexArray;
	class RdpVertexFormat;
	class RdpRhiCapabilities;
	class RdpDebug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::RDP::RdpDevice;
	using Texture = RHI::RDP::RdpTexture;
	using Buffer = RHI::RDP::RdpBuffer;
	using Shader = RHI::RDP::RdpShader;
	using ShaderProgram = RHI::RDP::RdpShaderProgram;
	using ShaderUniforms = RHI::RDP::RdpShaderUniforms;
	using ShaderUniformBlocks = RHI::RDP::RdpShaderUniformBlocks;
	using Uniform = RHI::RDP::RdpUniform;
	using UniformBlock = RHI::RDP::RdpUniformBlock;
	using UniformCache = RHI::RDP::RdpUniformCache;
	using UniformBlockCache = RHI::RDP::RdpUniformBlockCache;
	using Attribute = RHI::RDP::RdpAttribute;
	using Framebuffer = RHI::RDP::RdpFramebuffer;
	using Renderbuffer = RHI::RDP::RdpRenderbuffer;
	using RenderTarget = RHI::RDP::RdpRenderTarget;
	using VertexArray = RHI::RDP::RdpVertexArray;
	using VertexFormat = RHI::RDP::RdpVertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::RDP::RdpRhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::RDP::RdpDebug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_GXM)

// PlayStation Vita (sceGxm), shader tier. Its PowerVR SGX has unified shaders and sceGxm is a shader-only API, so
// it runs the same pipeline as OpenGL, just without vitaGL (the OpenGL|ES 2.0 translation layer) in between.
#define RHI_CAP_SHADERS
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_TRANSPARENT_RENDER_TARGETS
#define RHI_CAP_HEAVY_RESCALE_SHADERS
#define RHI_CAP_BATCHING

namespace nCine::RHI::GXM
{
	class GxmDevice;
	class GxmTexture;
	class GxmBufferObject;
	class GxmShader;
	class GxmShaderProgram;
	class GxmShaderUniforms;
	class GxmShaderUniformBlocks;
	class GxmUniform;
	class GxmUniformBlock;
	class GxmUniformCache;
	class GxmUniformBlockCache;
	class GxmAttribute;
	class GxmFramebuffer;
	class GxmRenderbuffer;
	class GxmRenderTarget;
	class GxmVertexArray;
	class GxmVertexFormat;
	class GxmRhiCapabilities;
	class GxmDebug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::GXM::GxmDevice;
	using Texture = RHI::GXM::GxmTexture;
	using Buffer = RHI::GXM::GxmBufferObject;
	using Shader = RHI::GXM::GxmShader;
	using ShaderProgram = RHI::GXM::GxmShaderProgram;
	using ShaderUniforms = RHI::GXM::GxmShaderUniforms;
	using ShaderUniformBlocks = RHI::GXM::GxmShaderUniformBlocks;
	using Uniform = RHI::GXM::GxmUniform;
	using UniformBlock = RHI::GXM::GxmUniformBlock;
	using UniformCache = RHI::GXM::GxmUniformCache;
	using UniformBlockCache = RHI::GXM::GxmUniformBlockCache;
	using Attribute = RHI::GXM::GxmAttribute;
	using Framebuffer = RHI::GXM::GxmFramebuffer;
	using Renderbuffer = RHI::GXM::GxmRenderbuffer;
	using RenderTarget = RHI::GXM::GxmRenderTarget;
	using VertexArray = RHI::GXM::GxmVertexArray;
	using VertexFormat = RHI::GXM::GxmVertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::GXM::GxmRhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::GXM::GxmDebug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_RSX)

// PlayStation 3 (RSX via librsx/libgcm_sys from PSL1GHT), shader tier. The RSX is a fully programmable NV47. The
// console has no runtime shader compiler, so the same Cg as on PS Vita is compiled offline to NV40 microcode by
// cgcomp and embedded per program variant. A program that doesn't fit the vp40/fp40 profiles has no microcode to bind
// (see `RsxShaderProgram`).
//
// `RHI_CAP_HEAVY_RESCALE_SHADERS` is not defined, because these filters don't fit the profiles: CleanEdge needs 92
// temporary registers (the limit is 64), SABR a TEXCOORD index out of range, and Monochrome an indexed texcoord fetch.
//
// `RHI_CAP_BATCHING` is not defined, because batched draws render nothing. Batched shaders index the instance array
// through the address register, and RPCS3 rejects the microcode cgcomp emits for it: it requires a register type in
// all three source slots of every instruction ("Src check failed. Aborting"). Real hardware is untested. It is not
// related to the fixed streaming-buffer race: re-tested after that fix (2026-08-11), letters were still missing or
// mangled. Do not define it again without new information about the microcode encoding.
//
// `RHI_CAP_STREAMING_TEXTURES`: the PPE can write to textures directly, both in 256 MB of GDDR3 (mapped through the
// GPU aperture) and in main XDR memory.
#define RHI_CAP_SHADERS
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_TRANSPARENT_RENDER_TARGETS
#define RHI_CAP_STREAMING_TEXTURES

namespace nCine::RHI::RSX
{
	class RsxDevice;
	class RsxTexture;
	class RsxBufferObject;
	class RsxShader;
	class RsxShaderProgram;
	class RsxShaderUniforms;
	class RsxShaderUniformBlocks;
	class RsxUniform;
	class RsxUniformBlock;
	class RsxUniformCache;
	class RsxUniformBlockCache;
	class RsxAttribute;
	class RsxFramebuffer;
	class RsxRenderbuffer;
	class RsxRenderTarget;
	class RsxVertexArray;
	class RsxVertexFormat;
	class RsxRhiCapabilities;
	class RsxDebug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::RSX::RsxDevice;
	using Texture = RHI::RSX::RsxTexture;
	using Buffer = RHI::RSX::RsxBufferObject;
	using Shader = RHI::RSX::RsxShader;
	using ShaderProgram = RHI::RSX::RsxShaderProgram;
	using ShaderUniforms = RHI::RSX::RsxShaderUniforms;
	using ShaderUniformBlocks = RHI::RSX::RsxShaderUniformBlocks;
	using Uniform = RHI::RSX::RsxUniform;
	using UniformBlock = RHI::RSX::RsxUniformBlock;
	using UniformCache = RHI::RSX::RsxUniformCache;
	using UniformBlockCache = RHI::RSX::RsxUniformBlockCache;
	using Attribute = RHI::RSX::RsxAttribute;
	using Framebuffer = RHI::RSX::RsxFramebuffer;
	using Renderbuffer = RHI::RSX::RsxRenderbuffer;
	using RenderTarget = RHI::RSX::RsxRenderTarget;
	using VertexArray = RHI::RSX::RsxVertexArray;
	using VertexFormat = RHI::RSX::RsxVertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::RSX::RsxRhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::RSX::RsxDebug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_GX2)

// Wii U (Latte, an R700-class GPU, via GX2 from wut), shader tier. The GLSL used by OpenGL is compiled offline by
// CafeGLSL and embedded per program variant (see `--emit-gx2` in Docs/ShaderCompiler.dox).
//
// `RHI_CAP_BATCHING`: a uniform block has 64 KB, which fits 585 sprite instances. Batched shaders are compiled with
// that `BATCH_SIZE` (see `Gx2Device::MaxBatchSize`).
//
// `RHI_CAP_STREAMING_TEXTURES`: textures are in MEM2, which the CPU can write to directly. Linear textures are
// flushed from the CPU cache on the next bind.
//
// `RHI_LINEAR_SUPERSAMPLE_RESOLVE` is a cost choice, not a capability: if only supersampling asks for the
// antialiasing subpass, `UpscaleRenderPass` skips it and scales the scene to the screen with a linear filter. The
// 2880x1620 subpass with its bicubic resolve costs about 11 ms with four players at 1080p. The linear one looks
// nearly the same (slightly softer, no more shimmer).
#define RHI_CAP_SHADERS
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_TRANSPARENT_RENDER_TARGETS
#define RHI_CAP_HEAVY_RESCALE_SHADERS
#define RHI_CAP_BATCHING
#define RHI_CAP_STREAMING_TEXTURES
#define RHI_LINEAR_SUPERSAMPLE_RESOLVE

namespace nCine::RHI::GX2
{
	class Gx2Device;
	class Gx2Texture;
	class Gx2BufferObject;
	class Gx2Shader;
	class Gx2ShaderProgram;
	class Gx2ShaderUniforms;
	class Gx2ShaderUniformBlocks;
	class Gx2Uniform;
	class Gx2UniformBlock;
	class Gx2UniformCache;
	class Gx2UniformBlockCache;
	class Gx2Attribute;
	class Gx2Framebuffer;
	class Gx2Renderbuffer;
	class Gx2RenderTarget;
	class Gx2VertexArray;
	class Gx2VertexFormat;
	class Gx2RhiCapabilities;
	class Gx2Debug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::GX2::Gx2Device;
	using Texture = RHI::GX2::Gx2Texture;
	using Buffer = RHI::GX2::Gx2BufferObject;
	using Shader = RHI::GX2::Gx2Shader;
	using ShaderProgram = RHI::GX2::Gx2ShaderProgram;
	using ShaderUniforms = RHI::GX2::Gx2ShaderUniforms;
	using ShaderUniformBlocks = RHI::GX2::Gx2ShaderUniformBlocks;
	using Uniform = RHI::GX2::Gx2Uniform;
	using UniformBlock = RHI::GX2::Gx2UniformBlock;
	using UniformCache = RHI::GX2::Gx2UniformCache;
	using UniformBlockCache = RHI::GX2::Gx2UniformBlockCache;
	using Attribute = RHI::GX2::Gx2Attribute;
	using Framebuffer = RHI::GX2::Gx2Framebuffer;
	using Renderbuffer = RHI::GX2::Gx2Renderbuffer;
	using RenderTarget = RHI::GX2::Gx2RenderTarget;
	using VertexArray = RHI::GX2::Gx2VertexArray;
	using VertexFormat = RHI::GX2::Gx2VertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::GX2::Gx2RhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::GX2::Gx2Debug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_D3D11)

// Direct3D 11, shader tier. It runs the same pipeline as OpenGL.
#define RHI_CAP_SHADERS
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_TRANSPARENT_RENDER_TARGETS
#define RHI_CAP_HEAVY_RESCALE_SHADERS
#define RHI_CAP_BATCHING
#define RHI_CAP_AUXILIARY_SWAPCHAINS

namespace nCine::RHI::D3D11
{
	class D3D11Device;
	class D3D11Texture;
	class D3D11BufferObject;
	class D3D11Shader;
	class D3D11ShaderProgram;
	class D3D11ShaderUniforms;
	class D3D11ShaderUniformBlocks;
	class D3D11Uniform;
	class D3D11UniformBlock;
	class D3D11UniformCache;
	class D3D11UniformBlockCache;
	class D3D11Attribute;
	class D3D11Framebuffer;
	class D3D11Renderbuffer;
	class D3D11RenderTarget;
	class D3D11VertexArray;
	class D3D11VertexFormat;
	class D3D11RhiCapabilities;
	class D3D11Debug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::D3D11::D3D11Device;
	using Texture = RHI::D3D11::D3D11Texture;
	using Buffer = RHI::D3D11::D3D11BufferObject;
	using Shader = RHI::D3D11::D3D11Shader;
	using ShaderProgram = RHI::D3D11::D3D11ShaderProgram;
	using ShaderUniforms = RHI::D3D11::D3D11ShaderUniforms;
	using ShaderUniformBlocks = RHI::D3D11::D3D11ShaderUniformBlocks;
	using Uniform = RHI::D3D11::D3D11Uniform;
	using UniformBlock = RHI::D3D11::D3D11UniformBlock;
	using UniformCache = RHI::D3D11::D3D11UniformCache;
	using UniformBlockCache = RHI::D3D11::D3D11UniformBlockCache;
	using Attribute = RHI::D3D11::D3D11Attribute;
	using Framebuffer = RHI::D3D11::D3D11Framebuffer;
	using Renderbuffer = RHI::D3D11::D3D11Renderbuffer;
	using RenderTarget = RHI::D3D11::D3D11RenderTarget;
	using VertexArray = RHI::D3D11::D3D11VertexArray;
	using VertexFormat = RHI::D3D11::D3D11VertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::D3D11::D3D11RhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::D3D11::D3D11Debug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_VULKAN)

// Vulkan, shader tier. Shaders are compiled offline to SPIR-V and embedded per program variant. SPIR-V has no profile
// limits, so all rescale filters are available.
#define RHI_CAP_SHADERS
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_TRANSPARENT_RENDER_TARGETS
#define RHI_CAP_HEAVY_RESCALE_SHADERS
#define RHI_CAP_BATCHING
#define RHI_CAP_AUXILIARY_SWAPCHAINS

namespace nCine::RHI::Vulkan
{
	class VulkanDevice;
	class VulkanTexture;
	class VulkanBufferObject;
	class VulkanShader;
	class VulkanShaderProgram;
	class VulkanShaderUniforms;
	class VulkanShaderUniformBlocks;
	class VulkanUniform;
	class VulkanUniformBlock;
	class VulkanUniformCache;
	class VulkanUniformBlockCache;
	class VulkanAttribute;
	class VulkanFramebuffer;
	class VulkanRenderbuffer;
	class VulkanRenderTarget;
	class VulkanVertexArray;
	class VulkanVertexFormat;
	class VulkanRhiCapabilities;
	class VulkanDebug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::Vulkan::VulkanDevice;
	using Texture = RHI::Vulkan::VulkanTexture;
	using Buffer = RHI::Vulkan::VulkanBufferObject;
	using Shader = RHI::Vulkan::VulkanShader;
	using ShaderProgram = RHI::Vulkan::VulkanShaderProgram;
	using ShaderUniforms = RHI::Vulkan::VulkanShaderUniforms;
	using ShaderUniformBlocks = RHI::Vulkan::VulkanShaderUniformBlocks;
	using Uniform = RHI::Vulkan::VulkanUniform;
	using UniformBlock = RHI::Vulkan::VulkanUniformBlock;
	using UniformCache = RHI::Vulkan::VulkanUniformCache;
	using UniformBlockCache = RHI::Vulkan::VulkanUniformBlockCache;
	using Attribute = RHI::Vulkan::VulkanAttribute;
	using Framebuffer = RHI::Vulkan::VulkanFramebuffer;
	using Renderbuffer = RHI::Vulkan::VulkanRenderbuffer;
	using RenderTarget = RHI::Vulkan::VulkanRenderTarget;
	using VertexArray = RHI::Vulkan::VulkanVertexArray;
	using VertexFormat = RHI::Vulkan::VulkanVertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::Vulkan::VulkanRhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::Vulkan::VulkanDebug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#elif defined(WITH_RHI_METAL)

// Metal, shader tier. Shaders are translated offline to MSL and compiled by the driver at load time. MSL has no
// profile limits, so all rescale filters are available.
#define RHI_CAP_SHADERS
#define RHI_CAP_FRAMEBUFFERS
#define RHI_CAP_TRANSPARENT_RENDER_TARGETS
#define RHI_CAP_HEAVY_RESCALE_SHADERS
#define RHI_CAP_BATCHING
#define RHI_CAP_AUXILIARY_SWAPCHAINS

namespace nCine::RHI::Metal
{
	class MetalDevice;
	class MetalTexture;
	class MetalBufferObject;
	class MetalShader;
	class MetalShaderProgram;
	class MetalShaderUniforms;
	class MetalShaderUniformBlocks;
	class MetalUniform;
	class MetalUniformBlock;
	class MetalUniformCache;
	class MetalUniformBlockCache;
	class MetalAttribute;
	class MetalFramebuffer;
	class MetalRenderbuffer;
	class MetalRenderTarget;
	class MetalVertexArray;
	class MetalVertexFormat;
	class MetalRhiCapabilities;
	class MetalDebug;
}

namespace nCine::RHI
{
	// Backend-neutral names (see the OpenGL backend above)
	using Device = RHI::Metal::MetalDevice;
	using Texture = RHI::Metal::MetalTexture;
	using Buffer = RHI::Metal::MetalBufferObject;
	using Shader = RHI::Metal::MetalShader;
	using ShaderProgram = RHI::Metal::MetalShaderProgram;
	using ShaderUniforms = RHI::Metal::MetalShaderUniforms;
	using ShaderUniformBlocks = RHI::Metal::MetalShaderUniformBlocks;
	using Uniform = RHI::Metal::MetalUniform;
	using UniformBlock = RHI::Metal::MetalUniformBlock;
	using UniformCache = RHI::Metal::MetalUniformCache;
	using UniformBlockCache = RHI::Metal::MetalUniformBlockCache;
	using Attribute = RHI::Metal::MetalAttribute;
	using Framebuffer = RHI::Metal::MetalFramebuffer;
	using Renderbuffer = RHI::Metal::MetalRenderbuffer;
	using RenderTarget = RHI::Metal::MetalRenderTarget;
	using VertexArray = RHI::Metal::MetalVertexArray;
	using VertexFormat = RHI::Metal::MetalVertexFormat;

	// Runtime capabilities of the selected backend
	using Capabilities = RHI::Metal::MetalRhiCapabilities;

	// Debug output and object labelling
	using Debug = RHI::Metal::MetalDebug;

	/**
		@brief Locates a sub-range within a buffer object, together with its mapped memory
	*/
	struct BufferRange
	{
		BufferRange()
			: object(nullptr), size(0), offset(0), mapBase(nullptr) {}

		/** @brief Buffer object the range belongs to */
		Buffer* object;
		/** @brief Size of the range in bytes */
		std::uint32_t size;
		/** @brief Byte offset of the range within the buffer object */
		std::uint32_t offset;
		/** @brief Base pointer of the mapped (or host) buffer memory */
		std::uint8_t* mapBase;
	};
}

#else
#	error No RHI backend selected - define WITH_RHI_GL (or another WITH_RHI_* backend)
#endif

// The full post-processing pipeline (scene and lighting framebuffers, blur chain, rescale/antialiasing passes) needs
// both shaders and render targets. Game code should check this macro instead of the two flags or a specific backend.
//
// Other backends run the direct tier: the scene is drawn into the screen buffer at the logical resolution,
// presentation stretches it to the display, and `CombineRenderer` composites the CPU lightmap. A backend without
// `RHI_CAP_SHADERS` has to provide `Device::ResizeScreenFramebuffer()`, and also `Device::BeginWindowPass()` and
// `Device::EndWindowPass()` for the interface drawn over the scene in window pixels.
#if defined(RHI_CAP_SHADERS) && defined(RHI_CAP_FRAMEBUFFERS)
#	define RHI_CAP_POSTPROCESSING
#endif

// Shaders of this build were compiled with `LOW_POWER_GPU` defined, so expensive per-pixel paths are replaced with
// cheaper ones. It says how much per-pixel work the GPU can sustain, not what the backend can do. Game code uses it
// to hide options that have no effect in such shaders (e.g., background dithering in `GraphicsOptionsSection`).
//
// Keep it in sync with everything that builds the shaders this way:
//  - sceGxm: Cg emitted offline by `ShaderCompiler --emit-cg` (PowerVR SGX543 in PS Vita)
//  - OpenGL ES2 profile: baked ESSL 100 sources (see Emit.cpp) and ".shader" files compiled at runtime (see
//    RuntimeShader.cpp). It is selected only for hardware that supports nothing newer.
#if defined(WITH_RHI_GXM) || defined(RHI_GL_PROFILE_ES2)
#	define RHI_LOW_POWER_GPU
#endif
