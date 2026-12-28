#include "XenonGl.h"

#if defined(WITH_XENON) && defined(WITH_RHI_LEGACYGL)

#include "../../Base/TimeStamp.h"
#include "../../../Main.h"

#include <Containers/SmallVector.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

extern "C"
{
#include <xenos/xe.h>
}

using namespace Death::Containers;

namespace nCine::Backends
{
	namespace
	{
		// The same layout as GL_T2F_C4UB_V3F has
		struct Vertex
		{
			float U, V;
			std::uint32_t Color;	// 0xRRGGBBAA
			float X, Y;
			// Everything is drawn in 2D, so the shader takes this as Q of the texture coordinate minus 1
			float Q;
		};

		static_assert(sizeof(Vertex) == 24, "Shaders depend on the size of Vertex");

		// There is no usable compiler of shaders for the GPU, so the following ones are assembled by hand. Each instruction
		// has 3 words, the first ones are pairs of control flow instructions.
		//
		// The vertex shader fetches vertices by itself according to the index in "r0.x":
		//	c0.xy	Scale of the position, c0.z has to be 0
		//	c1.xy	Offset of the position, c1.zw has to be (0, 1)
		//	c2.xy	Scale of the texture coordinate, c2.z has to be 0
		constexpr std::uint32_t VertexShader[] = {
			0x70153003, 0x00001200, 0xc2000000,		// exec (3 instructions), alloc position
			0x00001006, 0x00011200, 0xc4000000,		// exec (1 instruction), alloc interpolators
			0x00004007, 0x00002200, 0x00000000,		// exec (4 instructions) and end
			0x05f81000, 0x00252fc8, 0x00000006,		// vfetch r1.xy__, r0.x, vf0, FMT_32_32_FLOAT, Offset=0
			0x05f82000, 0x00060053, 0x00000206,		// vfetch r2.wzyx, r0.x, vf0, FMT_8_8_8_8, Offset=2
			0x05f80000, 0x00392a88, 0x00000306,		// vfetch r0.xyz1, r0.x, vf0, FMT_32_32_32_FLOAT, Offset=3
			0xc80f803e, 0x0010c000, 0x8b000001,		// mad oPos, r0.xyww, c0.xyzz, c1
			0xc80f0001, 0x0060c0c6, 0x8b010202,		// mad r1, r1.xyxx, c2.xyzz, c2.zzzz
			0xc8040001, 0x00c61b00, 0xc0000000,		// add r1.z, r0.z, r0.w
			0xc80f8000, 0x00000000, 0xc2010100,		// max o0, r1, r1
			0xc80f8001, 0x00000000, 0xc2020200		// max o1, r2, r2
		};

		// The pixel shaders have the texture coordinate in "r0" and the color in "r1"
		constexpr std::uint32_t PixelShaderColor[] = {
			0x00000000, 0x1001c400, 0x22000000,		// alloc colors, exec (1 instruction) and end
			0xc80f8000, 0x00000000, 0xc2010100		// max oC0, r1, r1
		};

		// Texel * color * c0
		constexpr std::uint32_t PixelShaderModulate[] = {
			0x00b05002, 0x00001200, 0xc4000000,		// exec (5 instructions), alloc colors
			0x00001007, 0x00002200, 0x00000000,		// exec (1 instruction) and end
			0x4c400000, 0x000000c6, 0xe2000000,		// rcp r0.z, r0.z
			0xc8030000, 0x0000c600, 0xc1000000,		// mul r0.xy, r0, r0.z
			0x90082001, 0x1f1ff688, 0x00004000,		// tfetch2D r2, r0.xy, tf0
			0xc80f0002, 0x00000000, 0xc1020100,		// mul r2, r2, r1
			0xc80f0002, 0x00000000, 0x81020000,		// mul r2, r2, c0
			0xc80f8000, 0x00000000, 0xc2020200		// max oC0, r2, r2
		};

		// The color where the texel has alpha
		constexpr std::uint32_t PixelShaderSilhouette[] = {
			0x00b05002, 0x00001200, 0xc4000000,		// exec (5 instructions), alloc colors
			0x00001007, 0x00002200, 0x00000000,		// exec (1 instruction) and end
			0x4c400000, 0x000000c6, 0xe2000000,		// rcp r0.z, r0.z
			0xc8030000, 0x0000c600, 0xc1000000,		// mul r0.xy, r0, r0.z
			0x90082001, 0x1f1ff688, 0x00004000,		// tfetch2D r2, r0.xy, tf0
			0xc8080002, 0x00000000, 0xc1020100,		// mul r2.w, r2, r1
			0xc8070002, 0x00000000, 0xc2010100,		// max r2.xyz, r1, r1
			0xc80f8000, 0x00000000, 0xc2020200		// max oC0, r2, r2
		};

		// mix(texel, color, color alpha), alpha is always c0.w
		constexpr std::uint32_t PixelShaderTintMix[] = {
			0x00b06002, 0x00001200, 0xc4000000,		// exec (6 instructions), alloc colors
			0x00001008, 0x00002200, 0x00000000,		// exec (1 instruction) and end
			0x4c400000, 0x000000c6, 0xe2000000,		// rcp r0.z, r0.z
			0xc8030000, 0x0000c600, 0xc1000000,		// mul r0.xy, r0, r0.z
			0x90082001, 0x1f1ff688, 0x00004000,		// tfetch2D r2, r0.xy, tf0
			0xc8070001, 0x02000000, 0xc0010200,		// add r1.xyz, r1, -r2
			0xc8070002, 0x00001b00, 0xeb010102,		// mad r2.xyz, r1, r1.w, r2
			0xc8080002, 0x00000000, 0x02000000,		// max r2.w, c0, c0
			0xc80f8000, 0x00000000, 0xc2020200		// max oC0, r2, r2
		};

		// SQ_PROGRAM_CNTL, both parts are merged by libxenon
		constexpr std::uint32_t VertexShaderControl = 2 |	// The last register
			(1 << 16) |										// VS_RESOURCE
			(1 << 20);										// Count of interpolators - 1
		constexpr std::uint32_t PixelShaderControl = (2 << 8) |	// The last register
			(1 << 17) |										// PS_RESOURCE
			(2 << 27);										// One color is exported

		// Linear textures have rows aligned to 256 bytes, libxenon aligns them only to 128 bytes
		constexpr std::int32_t LinearPitchAlignment = 64;
		// The GPU can copy only whole blocks out of its embedded memory
		constexpr std::int32_t ResolveAlignment = 8;
		// Size of the embedded memory in blocks of 80x16 pixels
		constexpr std::int32_t EdramTileCount = 2048;

		constexpr std::int32_t ScratchVertexCount = 8192;
		constexpr std::uint32_t MemoryPageSize = 4096;

		struct Texture
		{
			XenosSurface* Surface;
			GLint MinMagFilter;
			GLint WrapS, WrapT;
			// Index of the submission that uses it, so it must not be changed until the GPU finishes it
			std::uint32_t UsedBy;
			bool IsAllocated;
			// Something has been already rendered to it
			bool HasContent;
		};

		struct Framebuffer
		{
			GLuint Texture;
			bool IsAllocated;
		};

		struct Rect
		{
			std::int32_t X, Y, Width, Height;
		};

		// State the GPU already has. libxenon marks everything it's told as changed, so without it, each draw would send
		// all constants, the texture and registers again, which are about 1 kB of commands.
		struct AppliedState
		{
			float VertexConstants[3][4];
			float PixelScale;
			XenosShader* PixelShader;
			const XenosSurface* Surface;
			GLint Filter, WrapS, WrapT;
			std::int32_t Blend[4];
			std::int32_t Scissor[5];
			bool IsValid;
		};

		XenosDevice _xe;
		XenosShader* _vertexShader;
		XenosShader* _pixelShaderColor;
		XenosShader* _pixelShaderModulate;
		XenosShader* _pixelShaderSilhouette;
		XenosShader* _pixelShaderTintMix;

		SmallVector<Texture, 0> _textures;
		SmallVector<Framebuffer, 0> _framebuffers;
		std::uint32_t _submission = 1;

		// State of OpenGL
		GLuint _boundTexture;
		GLuint _boundFramebuffer;
		bool _textureEnabled;
		bool _blendEnabled;
		bool _scissorEnabled;
		GLenum _blendSrc = GL_ONE, _blendDst = GL_ZERO;
		GLenum _matrixMode = GL_MODELVIEW;
		GLenum _envMode = GL_MODULATE, _envCombineRgb = GL_MODULATE;
		float _envScale = 1.0f;
		float _projection[4] = { 1.0f, 1.0f, 0.0f, 0.0f };	// Scale and offset
		float _textureScale[2] = { 1.0f, 1.0f };
		float _clearColor[4];
		Rect _viewport;
		Rect _scissor;
		const Vertex* _vertexPointer;

		AppliedState _applied;

		// The framebuffer that is in the embedded memory of the GPU
		GLuint _activeFramebuffer;
		bool _hasActiveFramebuffer;
		bool _activeFramebufferChanged;
		bool _screenHasContent;

		// Vertices of the immediate mode and quads drawn by this implementation
		alignas(128) Vertex _scratchVertices[ScratchVertexCount];
		std::int32_t _scratchVertexCount;
		std::int32_t _immediateFirst;
		GLenum _immediateMode;
		Vertex _immediateVertex;

		XenosShader* CreateShader(std::int32_t type, const std::uint32_t* code, std::uint32_t size, std::uint32_t programControl)
		{
			// It has to look like a file created by the original compiler
			struct Container
			{
				XenosShaderHeader Header;
				XenosShaderData Data;
			};

			std::uint8_t* memory = static_cast<std::uint8_t*>(std::calloc(1, sizeof(Container) + size));
			FATAL_ASSERT(memory != nullptr);
			Container* container = reinterpret_cast<Container*>(memory);
			container->Header.magic = (type == SHADER_TYPE_PIXEL ? 0x102a1100 : 0x102a1101);
			container->Header.offset = sizeof(Container);
			container->Header.off_shader = offsetof(Container, Data);
			container->Data.sh_size = size;
			container->Data.program_control = programControl;
			std::memcpy(memory + sizeof(Container), code, size);

			XenosShader* shader = Xe_LoadShaderFromMemory(&_xe, memory);
			Xe_InstantiateShader(&_xe, shader, 0);
			return shader;
		}

		void WaitForGpu()
		{
			Xe_Sync(&_xe);
			_submission++;
			_scratchVertexCount = 0;
		}

		Texture* GetTexture(GLuint name)
		{
			return (name != 0 && name <= _textures.size() && _textures[name - 1].IsAllocated ? &_textures[name - 1] : nullptr);
		}

		Texture* GetFramebufferTexture(GLuint name)
		{
			return (name != 0 && name <= _framebuffers.size() ? GetTexture(_framebuffers[name - 1].Texture) : nullptr);
		}

		XenosSurface* GetFramebufferSurface(GLuint name)
		{
			if (name == 0) {
				return Xe_GetFramebufferSurface(&_xe);
			}
			Texture* texture = GetFramebufferTexture(name);
			return (texture != nullptr ? texture->Surface : nullptr);
		}

		/** @brief Returns the surface with the size rounded up to what the GPU can copy, the memory is always large enough */
		XenosSurface GetResolvableSurface(GLuint name)
		{
			XenosSurface surface = *GetFramebufferSurface(name);
			if (name != 0) {
				surface.width = (surface.width + ResolveAlignment - 1) & ~(ResolveAlignment - 1);
				surface.height = (surface.height + ResolveAlignment - 1) & ~(ResolveAlignment - 1);
			}
			return surface;
		}

		/** @brief Everything will be sent to the GPU again with the next draw */
		void InvalidateAppliedState()
		{
			_applied.IsValid = false;
			// Not every draw has a texture
			_applied.Surface = nullptr;
		}

		void ReleaseSurface(Texture& texture)
		{
			if (texture.Surface != nullptr) {
				if (texture.UsedBy == _submission) {
					WaitForGpu();
				}
				Xe_DestroyTexture(&_xe, texture.Surface);
				texture.Surface = nullptr;
				// Another texture can get the same address
				_applied.Surface = nullptr;
			}
			texture.HasContent = false;
		}

		void CreateSurface(Texture& texture, std::int32_t width, std::int32_t height, bool isTiled)
		{
			ReleaseSurface(texture);
			const std::int32_t alignment = (isTiled ? 1 : LinearPitchAlignment);
			texture.Surface = Xe_CreateTexture(&_xe, (width + alignment - 1) & ~(alignment - 1), height, 1, XE_FMT_8888 | XE_FMT_BGRA, isTiled ? 1 : 0);
			texture.Surface->width = width;
		}

		void SetSampler(XenosSurface* surface, GLint filter, GLint wrapS, GLint wrapT)
		{
			if (_applied.Surface == surface && _applied.Filter == filter && _applied.WrapS == wrapS && _applied.WrapT == wrapT) {
				return;
			}
			_applied.Surface = surface;
			_applied.Filter = filter;
			_applied.WrapS = wrapS;
			_applied.WrapT = wrapT;

			const auto mapWrap = [](GLint wrap) -> int {
				switch (wrap) {
					case GL_REPEAT: return XE_TEXADDR_WRAP;
					case GL_MIRRORED_REPEAT: return XE_TEXADDR_MIRROR;
					default: return XE_TEXADDR_CLAMP;
				}
			};
			surface->u_addressing = mapWrap(wrapS);
			surface->v_addressing = mapWrap(wrapT);
			Xe_SetTexture(&_xe, 0, surface);

			// libxenon always uses linear filter for minification and assumes B, G, R, A, which only the GPU itself writes.
			// The surface has no mip levels, so also don't let the GPU look for them.
			const std::uint32_t linear = (filter == GL_LINEAR ? 1 : 0);
			const std::uint32_t swizzle = (surface->tiled ? 0x60a : 0x688);
			_xe.fetch_constants[3] = (swizzle << 1) | (linear << 19) | (linear << 21) | (2 << 23);
			_xe.fetch_constants[4] = 0;
			_xe.fetch_constants[5] = (1 << 9);
		}

		void DrawVertices(const Vertex* vertices, std::int32_t primitive, std::int32_t vertexCount)
		{
			// Everything in the memory is accessible by the GPU, so the vertices don't have to be copied, only the CPU cache
			// has to be written back and the cache of the GPU has to be invalidated, which works with whole pages
			const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(vertices);
			const std::int32_t offset = std::int32_t(address & (MemoryPageSize - 1));

			XenosVertexBuffer vertexBuffer {};
			vertexBuffer.base = reinterpret_cast<void*>(address - offset);
			vertexBuffer.phys_base = std::uint32_t(address - offset) & ~0x80000000U;
			vertexBuffer.space = offset + vertexCount * std::int32_t(sizeof(Vertex));
			Xe_VB_Lock(&_xe, &vertexBuffer, 0, vertexBuffer.space, XE_LOCK_WRITE);
			Xe_VB_Unlock(&_xe, &vertexBuffer);
			Xe_SetStreamSource(&_xe, 0, &vertexBuffer, offset, 0);

			std::int32_t primitiveCount;
			switch (primitive) {
				case XE_PRIMTYPE_LINESTRIP: primitiveCount = vertexCount - 1; break;
				case XE_PRIMTYPE_TRIANGLESTRIP: primitiveCount = vertexCount - 2; break;
				case XE_PRIMTYPE_QUADLIST: primitiveCount = vertexCount / 4; break;
				default: primitiveCount = vertexCount / 3; break;
			}
			Xe_DrawPrimitive(&_xe, primitive, 0, primitiveCount);
			_applied.IsValid = true;
			_activeFramebufferChanged = true;
		}

		Vertex* AllocateScratchVertices(std::int32_t count)
		{
			if (_scratchVertexCount + count > ScratchVertexCount) {
				WaitForGpu();
			}
			Vertex* vertices = &_scratchVertices[_scratchVertexCount];
			_scratchVertexCount += count;
			return vertices;
		}

		/** @brief Sets the transformation from pixels with the origin at the top left corner */
		void SetTransform(float scaleX, float scaleY, float offsetX, float offsetY, float textureScaleX, float textureScaleY)
		{
			// Pixel centers are at integer coordinates as in Direct3D 9
			const float unitX = 2.0f / float(_xe.vp_xres);
			const float unitY = -2.0f / float(_xe.vp_yres);
			const float constants[3][4] = {
				{ scaleX * unitX, scaleY * unitY, 0.0f, 0.0f },
				{ (offsetX - 0.5f) * unitX - 1.0f, (offsetY - 0.5f) * unitY + 1.0f, 0.0f, 1.0f },
				{ textureScaleX, textureScaleY, 0.0f, 0.0f }
			};
			if (!_applied.IsValid || std::memcmp(_applied.VertexConstants, constants, sizeof(constants)) != 0) {
				std::memcpy(_applied.VertexConstants, constants, sizeof(constants));
				Xe_SetVertexShaderConstantF(&_xe, 0, constants[0], 3);
			}
		}

		void SetPixelShader(XenosShader* shader, float scale)
		{
			if (!_applied.IsValid || _applied.PixelScale != scale) {
				_applied.PixelScale = scale;
				const float constants[4] = { scale, scale, scale, 1.0f };
				Xe_SetPixelShaderConstantF(&_xe, 0, constants, 1);
			}
			if (!_applied.IsValid || _applied.PixelShader != shader) {
				_applied.PixelShader = shader;
				Xe_SetShader(&_xe, SHADER_TYPE_PIXEL, shader, 0);
				Xe_SetShader(&_xe, SHADER_TYPE_VERTEX, _vertexShader, 0);
			}
		}

		void SetBlendFactors(std::int32_t src, std::int32_t dst, std::int32_t srcAlpha, std::int32_t dstAlpha)
		{
			const std::int32_t blend[] = { src, dst, srcAlpha, dstAlpha };
			if (!_applied.IsValid || std::memcmp(_applied.Blend, blend, sizeof(blend)) != 0) {
				std::memcpy(_applied.Blend, blend, sizeof(blend));
				Xe_SetBlendControl(&_xe, src, XE_BLENDOP_ADD, dst, srcAlpha, XE_BLENDOP_ADD, dstAlpha);
			}
		}

		/** @brief Limits drawing to a rectangle, or to the whole framebuffer if @p enable is 0 */
		void SetScissorRect(std::int32_t enable, std::int32_t left, std::int32_t top, std::int32_t right, std::int32_t bottom)
		{
			const std::int32_t scissor[] = { enable, left, top, right, bottom };
			if (!_applied.IsValid || std::memcmp(_applied.Scissor, scissor, sizeof(scissor)) != 0) {
				std::memcpy(_applied.Scissor, scissor, sizeof(scissor));
				Xe_SetScissor(&_xe, enable, left, top, right, bottom);
			}
		}

		/** @brief Fills a rectangle of the active framebuffer with a color or with the whole texture */
		void DrawRectangle(const Rect& rect, XenosSurface* surface, std::uint32_t color)
		{
			const float left = float(rect.X), top = float(rect.Y);
			const float right = float(rect.X + rect.Width), bottom = float(rect.Y + rect.Height);
			Vertex* vertices = AllocateScratchVertices(4);
			vertices[0] = { 0.0f, 0.0f, color, left, top, 0.0f };
			vertices[1] = { 1.0f, 0.0f, color, right, top, 0.0f };
			vertices[2] = { 0.0f, 1.0f, color, left, bottom, 0.0f };
			vertices[3] = { 1.0f, 1.0f, color, right, bottom, 0.0f };

			SetTransform(1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f);
			if (surface != nullptr) {
				SetSampler(surface, GL_NEAREST, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE);
			}
			SetPixelShader(surface != nullptr ? _pixelShaderModulate : _pixelShaderColor, 1.0f);
			SetBlendFactors(XE_BLEND_ONE, XE_BLEND_ZERO, XE_BLEND_ONE, XE_BLEND_ZERO);
			SetScissorRect(0, -1, -1, -1, -1);
			DrawVertices(vertices, XE_PRIMTYPE_TRIANGLESTRIP, 4);
		}

		/** @brief Copies the active framebuffer from the embedded memory to its texture */
		void ResolveActiveFramebuffer()
		{
			if (!_hasActiveFramebuffer || !_activeFramebufferChanged || GetFramebufferSurface(_activeFramebuffer) == nullptr) {
				return;
			}
			XenosSurface surface = GetResolvableSurface(_activeFramebuffer);
			Xe_ResolveInto(&_xe, &surface, XE_SOURCE_COLOR, 0);
			// It uses its own shaders, texture and registers
			InvalidateAppliedState();
			_activeFramebufferChanged = false;
			if (_activeFramebuffer == 0) {
				_screenHasContent = true;
			} else {
				GetFramebufferTexture(_activeFramebuffer)->HasContent = true;
			}
		}

		/** @brief Sets registers of the GPU that libxenon doesn't, so it doesn't depend on what ran before */
		void SetMissingRegisters()
		{
			const auto put = [](std::uint32_t value) {
				static_cast<volatile std::uint32_t*>(_xe.rb_secondary)[_xe.rb_secondary_wptr++] = value;
			};
			constexpr std::uint32_t One = 0x3f800000;
			put(0x00052303);
			// PA_CL_GB_*, everything outside the viewport is clipped
			put(One); put(One); put(One); put(One);
			// SQ_VS_CONST and SQ_PS_CONST, 256 constants of the vertex shader are followed by 256 constants of the pixel shader
			put((255 << 12) | 0);
			put((255 << 12) | 256);
		}

		/**
			@brief Makes the bound framebuffer active

			There is only one framebuffer in the embedded memory at a time, so the previous content has to be drawn back
			if it should be preserved.
		*/
		bool ActivateBoundFramebuffer(bool preserveContent)
		{
			if (_hasActiveFramebuffer && _activeFramebuffer == _boundFramebuffer) {
				return true;
			}
			if (GetFramebufferSurface(_boundFramebuffer) == nullptr) {
				return false;
			}
			ResolveActiveFramebuffer();

			static XenosSurface renderTarget;
			renderTarget = GetResolvableSurface(_boundFramebuffer);
			Xe_SetRenderTarget(&_xe, &renderTarget);
			InvalidateAppliedState();
			const std::int32_t tileCount = ((renderTarget.width + 79) / 80 + 1) / 2 * 2 * ((renderTarget.height + 15) / 16);
			if (_xe.edram_color0base + tileCount > EdramTileCount) {
				// 1080p fits only without the depth buffer, which isn't used
				_xe.edram_color0base = 0;
			}

			SetMissingRegisters();

			_activeFramebuffer = _boundFramebuffer;
			_hasActiveFramebuffer = true;
			_activeFramebufferChanged = false;

			Texture* texture = GetFramebufferTexture(_activeFramebuffer);
			if (texture != nullptr) {
				texture->UsedBy = _submission;
			}
			if (preserveContent && (texture != nullptr ? texture->HasContent : _screenHasContent)) {
				DrawRectangle({ 0, 0, renderTarget.width, renderTarget.height }, &renderTarget, 0xffffffff);
			}
			// It would be otherwise uploaded only with the next change
			InvalidateAppliedState();
			return true;
		}

		/** @brief Returns the visible part of the bound framebuffer with the origin at the top left corner */
		Rect GetScissorRect()
		{
			const XenosSurface* surface = GetFramebufferSurface(_boundFramebuffer);
			if (!_scissorEnabled) {
				return { 0, 0, surface->width, surface->height };
			}
			// The first row of a texture is the bottom one in OpenGL
			const std::int32_t top = (_boundFramebuffer != 0 ? _scissor.Y : surface->height - _scissor.Y - _scissor.Height);
			const std::int32_t x0 = std::max(_scissor.X, 0), y0 = std::max(top, 0);
			const std::int32_t x1 = std::min(_scissor.X + _scissor.Width, std::int32_t(surface->width));
			const std::int32_t y1 = std::min(top + _scissor.Height, std::int32_t(surface->height));
			return { x0, y0, std::max(x1 - x0, 0), std::max(y1 - y0, 0) };
		}

		int MapBlendFactor(GLenum factor, bool alpha)
		{
			switch (factor) {
				case GL_ZERO: return XE_BLEND_ZERO;
				case GL_SRC_COLOR: return (alpha ? XE_BLEND_SRCALPHA : XE_BLEND_SRCCOLOR);
				case GL_ONE_MINUS_SRC_COLOR: return (alpha ? XE_BLEND_INVSRCALPHA : XE_BLEND_INVSRCCOLOR);
				case GL_SRC_ALPHA: return XE_BLEND_SRCALPHA;
				case GL_ONE_MINUS_SRC_ALPHA: return XE_BLEND_INVSRCALPHA;
				case GL_DST_ALPHA: return XE_BLEND_DESTALPHA;
				case GL_ONE_MINUS_DST_ALPHA: return XE_BLEND_INVDESTALPHA;
				case GL_DST_COLOR: return (alpha ? XE_BLEND_DESTALPHA : XE_BLEND_DESTCOLOR);
				case GL_ONE_MINUS_DST_COLOR: return (alpha ? XE_BLEND_INVDESTALPHA : XE_BLEND_INVDESTCOLOR);
				default: return XE_BLEND_ONE;
			}
		}

		void Draw(const Vertex* vertices, GLenum mode, std::int32_t count)
		{
			std::int32_t primitive, minCount;
			switch (mode) {
				case GL_LINE_STRIP: primitive = XE_PRIMTYPE_LINESTRIP; minCount = 2; break;
				case GL_TRIANGLE_STRIP: primitive = XE_PRIMTYPE_TRIANGLESTRIP; minCount = 3; break;
				case GL_QUADS: primitive = XE_PRIMTYPE_QUADLIST; minCount = 4; break;
				default: primitive = XE_PRIMTYPE_TRIANGLELIST; minCount = 3; break;
			}
			if (count < minCount || GetFramebufferSurface(_boundFramebuffer) == nullptr) {
				return;
			}
			const Rect scissor = GetScissorRect();
			if (scissor.Width == 0 || scissor.Height == 0 || !ActivateBoundFramebuffer(true)) {
				return;
			}

			// From the projection to pixels of the viewport and then to rows of the framebuffer
			const float scaleX = _projection[0] * _viewport.Width * 0.5f;
			const float offsetX = _viewport.X + (_projection[2] + 1.0f) * _viewport.Width * 0.5f;
			float scaleY = _projection[1] * _viewport.Height * 0.5f;
			float offsetY = _viewport.Y + (_projection[3] + 1.0f) * _viewport.Height * 0.5f;
			if (_boundFramebuffer == 0) {
				scaleY = -scaleY;
				offsetY = GetFramebufferSurface(0)->height - offsetY;
			}
			SetTransform(scaleX, scaleY, offsetX, offsetY, _textureScale[0], _textureScale[1]);

			Texture* texture = (_textureEnabled ? GetTexture(_boundTexture) : nullptr);
			if (texture != nullptr && texture->Surface != nullptr) {
				texture->UsedBy = _submission;
				SetSampler(texture->Surface, texture->MinMagFilter, texture->WrapS, texture->WrapT);

				if (_envMode != GL_MODULATE && _envCombineRgb == GL_REPLACE) {
					SetPixelShader(_pixelShaderSilhouette, 1.0f);
				} else if (_envMode != GL_MODULATE && _envCombineRgb == GL_INTERPOLATE) {
					SetPixelShader(_pixelShaderTintMix, 1.0f);
				} else {
					SetPixelShader(_pixelShaderModulate, _envMode != GL_MODULATE ? _envScale : 1.0f);
				}
			} else {
				SetPixelShader(_pixelShaderColor, 1.0f);
			}

			const GLenum src = (_blendEnabled ? _blendSrc : GL_ONE), dst = (_blendEnabled ? _blendDst : GL_ZERO);
			SetBlendFactors(MapBlendFactor(src, false), MapBlendFactor(dst, false), MapBlendFactor(src, true), MapBlendFactor(dst, true));
			SetScissorRect(1, scissor.X, scissor.Y, scissor.X + scissor.Width, scissor.Y + scissor.Height);
			DrawVertices(vertices, primitive, count);
		}
	}

	void XenonGlInitialize()
	{
		Xe_Init(&_xe);

		_vertexShader = CreateShader(SHADER_TYPE_VERTEX, VertexShader, sizeof(VertexShader), VertexShaderControl);
		_pixelShaderColor = CreateShader(SHADER_TYPE_PIXEL, PixelShaderColor, sizeof(PixelShaderColor), PixelShaderControl);
		_pixelShaderModulate = CreateShader(SHADER_TYPE_PIXEL, PixelShaderModulate, sizeof(PixelShaderModulate), PixelShaderControl);
		_pixelShaderSilhouette = CreateShader(SHADER_TYPE_PIXEL, PixelShaderSilhouette, sizeof(PixelShaderSilhouette), PixelShaderControl);
		_pixelShaderTintMix = CreateShader(SHADER_TYPE_PIXEL, PixelShaderTintMix, sizeof(PixelShaderTintMix), PixelShaderControl);

		Xe_SetRenderTarget(&_xe, Xe_GetFramebufferSurface(&_xe));
		Xe_InvalidateState(&_xe);
		Xe_SetZEnable(&_xe, 0);
		Xe_SetZWrite(&_xe, 0);
		Xe_SetCullMode(&_xe, XE_CULL_NONE);
		Xe_SetFillMode(&_xe, XE_FILL_SOLID, XE_FILL_SOLID);
		Xe_SetAlphaTestEnable(&_xe, 0);
	}

	void XenonGlSwapBuffers()
	{
		if (_hasActiveFramebuffer && _activeFramebuffer != 0) {
			ResolveActiveFramebuffer();
		}
		// Let the GPU draw everything, so only the copy remains for the vertical blank
		Xe_Execute(&_xe);

		// The status could never change if the display was turned off, so the wait is limited
		const TimeStamp waitStart = TimeStamp::Now();
		while (!Xe_IsVBlank(&_xe) && waitStart.GetMillisecondsSince() < 20.0f) {
		}

		ResolveActiveFramebuffer();
		WaitForGpu();

		_hasActiveFramebuffer = false;
		_screenHasContent = false;
	}
}

using namespace nCine::Backends;

void glEnable(GLenum cap)
{
	switch (cap) {
		case GL_TEXTURE_2D: _textureEnabled = true; break;
		case GL_BLEND: _blendEnabled = true; break;
		case GL_SCISSOR_TEST: _scissorEnabled = true; break;
	}
}

void glDisable(GLenum cap)
{
	switch (cap) {
		case GL_TEXTURE_2D: _textureEnabled = false; break;
		case GL_BLEND: _blendEnabled = false; break;
		case GL_SCISSOR_TEST: _scissorEnabled = false; break;
	}
}

void glBlendFunc(GLenum src, GLenum dst)
{
	_blendSrc = src;
	_blendDst = dst;
}

void glDepthMask(GLboolean flag)
{
	static_cast<void>(flag);
}

void glShadeModel(GLenum mode)
{
	static_cast<void>(mode);
}

void glPixelStorei(GLenum name, GLint value)
{
	static_cast<void>(name);
	static_cast<void>(value);
}

void glGetIntegerv(GLenum name, GLint* values)
{
	*values = (name == GL_MAX_TEXTURE_SIZE ? 8192 : 0);
}

const GLubyte* glGetString(GLenum name)
{
	const char* result;
	switch (name) {
		case GL_VENDOR: result = "libxenon"; break;
		case GL_RENDERER: result = "Xenos"; break;
		case GL_VERSION: result = "1.3"; break;
		case GL_EXTENSIONS: result = "GL_ARB_texture_non_power_of_two"; break;
		default: result = ""; break;
	}
	return reinterpret_cast<const GLubyte*>(result);
}

GLenum glGetError()
{
	return GL_NO_ERROR;
}

void glViewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
	_viewport = { x, y, width, height };
}

void glScissor(GLint x, GLint y, GLsizei width, GLsizei height)
{
	_scissor = { x, y, width, height };
}

void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
	_clearColor[0] = r;
	_clearColor[1] = g;
	_clearColor[2] = b;
	_clearColor[3] = a;
}

void glClear(GLbitfield mask)
{
	const XenosSurface* surface = GetFramebufferSurface(_boundFramebuffer);
	if ((mask & GL_COLOR_BUFFER_BIT) == 0 || surface == nullptr) {
		return;
	}
	const Rect rect = GetScissorRect();
	const bool isWhole = (rect.Width == surface->width && rect.Height == surface->height);
	if (rect.Width == 0 || rect.Height == 0 || !ActivateBoundFramebuffer(!isWhole)) {
		return;
	}
	std::uint32_t color = 0;
	for (float channel : _clearColor) {
		color = (color << 8) | std::uint32_t(std::clamp(channel, 0.0f, 1.0f) * 255.0f + 0.5f);
	}
	DrawRectangle(rect, nullptr, color);
}

void glMatrixMode(GLenum mode)
{
	_matrixMode = mode;
}

void glLoadIdentity()
{
	if (_matrixMode == GL_PROJECTION) {
		_projection[0] = _projection[1] = 1.0f;
		_projection[2] = _projection[3] = 0.0f;
	} else if (_matrixMode == GL_TEXTURE) {
		_textureScale[0] = _textureScale[1] = 1.0f;
	}
}

void glScalef(GLfloat x, GLfloat y, GLfloat z)
{
	static_cast<void>(z);
	if (_matrixMode == GL_TEXTURE) {
		_textureScale[0] *= x;
		_textureScale[1] *= y;
	}
}

void glOrtho(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble zNear, GLdouble zFar)
{
	static_cast<void>(zNear);
	static_cast<void>(zFar);
	if (_matrixMode == GL_PROJECTION) {
		_projection[0] = float(2.0 / (right - left));
		_projection[1] = float(2.0 / (top - bottom));
		_projection[2] = float(-(right + left) / (right - left));
		_projection[3] = float(-(top + bottom) / (top - bottom));
	}
}

void glGenTextures(GLsizei count, GLuint* names)
{
	std::size_t next = 0;
	for (GLsizei i = 0; i < count; i++) {
		while (next < _textures.size() && _textures[next].IsAllocated) {
			next++;
		}
		if (next == _textures.size()) {
			_textures.emplace_back();
		}
		_textures[next] = { nullptr, GL_LINEAR, GL_REPEAT, GL_REPEAT, 0, true, false };
		names[i] = GLuint(next + 1);
	}
}

void glDeleteTextures(GLsizei count, const GLuint* names)
{
	for (GLsizei i = 0; i < count; i++) {
		Texture* texture = GetTexture(names[i]);
		if (texture == nullptr) {
			continue;
		}
		if (_hasActiveFramebuffer && GetFramebufferTexture(_activeFramebuffer) == texture) {
			_hasActiveFramebuffer = false;
		}
		ReleaseSurface(*texture);
		texture->IsAllocated = false;
		if (_boundTexture == names[i]) {
			_boundTexture = 0;
		}
	}
}

void glBindTexture(GLenum target, GLuint name)
{
	static_cast<void>(target);
	_boundTexture = name;
}

void glTexParameteri(GLenum target, GLenum name, GLint value)
{
	static_cast<void>(target);
	Texture* texture = GetTexture(_boundTexture);
	if (texture == nullptr) {
		return;
	}
	switch (name) {
		// Both filters are always the same
		case GL_TEXTURE_MIN_FILTER:
		case GL_TEXTURE_MAG_FILTER: texture->MinMagFilter = value; break;
		case GL_TEXTURE_WRAP_S: texture->WrapS = value; break;
		case GL_TEXTURE_WRAP_T: texture->WrapT = value; break;
	}
}

void glTexEnvi(GLenum target, GLenum name, GLint value)
{
	static_cast<void>(target);
	// The remaining parameters are always the same for each combination of these two
	switch (name) {
		case GL_TEXTURE_ENV_MODE: _envMode = GLenum(value); break;
		case GL_COMBINE_RGB: _envCombineRgb = GLenum(value); break;
	}
}

void glTexEnvf(GLenum target, GLenum name, GLfloat value)
{
	static_cast<void>(target);
	if (name == GL_RGB_SCALE) {
		_envScale = value;
	}
}

void glTexEnvfv(GLenum target, GLenum name, const GLfloat* values)
{
	static_cast<void>(target);
	static_cast<void>(name);
	static_cast<void>(values);
}

void glTexImage2D(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid* pixels)
{
	static_cast<void>(internalFormat);
	static_cast<void>(border);
	Texture* texture = GetTexture(_boundTexture);
	if (texture == nullptr || level != 0 || width <= 0 || height <= 0) {
		return;
	}
	// The GPU can render only to tiled textures, and the ones without data are mostly used for it
	const bool isTiled = (pixels == nullptr);
	if (texture->Surface == nullptr || texture->Surface->width != width || texture->Surface->height != height ||
		(texture->Surface->tiled != 0) != isTiled) {
		CreateSurface(*texture, width, height, isTiled);
	}
	if (pixels != nullptr) {
		glTexSubImage2D(target, level, 0, 0, width, height, format, type, pixels);
	}
}

void glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid* pixels)
{
	static_cast<void>(target);
	static_cast<void>(format);
	static_cast<void>(type);
	Texture* texture = GetTexture(_boundTexture);
	if (texture == nullptr || texture->Surface == nullptr || level != 0) {
		return;
	}
	if (texture->Surface->tiled) {
		if (texture->HasContent) {
			return;
		}
		// It was only allocated so far and it's not going to be rendered to
		CreateSurface(*texture, texture->Surface->width, texture->Surface->height, false);
	}
	if (texture->UsedBy == _submission) {
		// It's used by something that hasn't been drawn yet
		WaitForGpu();
	}
	XenosSurface* surface = texture->Surface;
	std::uint8_t* dst = static_cast<std::uint8_t*>(Xe_Surface_LockRect(&_xe, surface, 0, 0, 0, 0, XE_LOCK_WRITE)) + y * surface->wpitch + x * 4;
	const std::uint8_t* src = static_cast<const std::uint8_t*>(pixels);
	for (GLsizei i = 0; i < height; i++) {
		std::memcpy(dst, src, std::size_t(width) * 4);
		dst += surface->wpitch;
		src += width * 4;
	}
	Xe_Surface_Unlock(&_xe, surface);
}

void glCopyTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height)
{
	// Needed only if there were no framebuffer objects
	static_cast<void>(target);
	static_cast<void>(level);
	static_cast<void>(xoffset);
	static_cast<void>(yoffset);
	static_cast<void>(x);
	static_cast<void>(y);
	static_cast<void>(width);
	static_cast<void>(height);
}

void glInterleavedArrays(GLenum format, GLsizei stride, const GLvoid* pointer)
{
	static_cast<void>(format);
	static_cast<void>(stride);
	_vertexPointer = static_cast<const Vertex*>(pointer);
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
	Draw(_vertexPointer + first, mode, count);
}

void glBegin(GLenum mode)
{
	if (_scratchVertexCount > ScratchVertexCount / 2) {
		// All vertices of one primitive have to fit
		WaitForGpu();
	}
	_immediateMode = mode;
	_immediateFirst = _scratchVertexCount;
	_immediateVertex.Q = 0.0f;
}

void glEnd()
{
	const std::int32_t count = _scratchVertexCount - _immediateFirst;
	Draw(&_scratchVertices[_immediateFirst], _immediateMode, count);
}

void glColor4ubv(const GLubyte* color)
{
	std::memcpy(&_immediateVertex.Color, color, sizeof(_immediateVertex.Color));
}

void glTexCoord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q)
{
	static_cast<void>(r);
	_immediateVertex.U = s;
	_immediateVertex.V = t;
	_immediateVertex.Q = q - 1.0f;
}

void glVertex3f(GLfloat x, GLfloat y, GLfloat z)
{
	static_cast<void>(z);
	_immediateVertex.X = x;
	_immediateVertex.Y = y;
	if (_scratchVertexCount < ScratchVertexCount) {
		_scratchVertices[_scratchVertexCount++] = _immediateVertex;
	}
}

void glGenFramebuffers(GLsizei count, GLuint* names)
{
	std::size_t next = 0;
	for (GLsizei i = 0; i < count; i++) {
		while (next < _framebuffers.size() && _framebuffers[next].IsAllocated) {
			next++;
		}
		if (next == _framebuffers.size()) {
			_framebuffers.emplace_back();
		}
		_framebuffers[next] = { 0, true };
		names[i] = GLuint(next + 1);
	}
}

void glDeleteFramebuffers(GLsizei count, const GLuint* names)
{
	for (GLsizei i = 0; i < count; i++) {
		if (names[i] == 0 || names[i] > _framebuffers.size()) {
			continue;
		}
		if (_hasActiveFramebuffer && _activeFramebuffer == names[i]) {
			ResolveActiveFramebuffer();
			_hasActiveFramebuffer = false;
		}
		if (_boundFramebuffer == names[i]) {
			_boundFramebuffer = 0;
		}
		_framebuffers[names[i] - 1] = { 0, false };
	}
}

void glBindFramebuffer(GLenum target, GLuint name)
{
	// The content is moved only when something is drawn
	static_cast<void>(target);
	_boundFramebuffer = name;
}

void glFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textureTarget, GLuint texture, GLint level)
{
	static_cast<void>(target);
	static_cast<void>(attachment);
	static_cast<void>(textureTarget);
	static_cast<void>(level);
	if (_boundFramebuffer == 0 || _boundFramebuffer > _framebuffers.size()) {
		return;
	}
	if (_hasActiveFramebuffer && _activeFramebuffer == _boundFramebuffer) {
		ResolveActiveFramebuffer();
		_hasActiveFramebuffer = false;
	}
	_framebuffers[_boundFramebuffer - 1].Texture = texture;
}

GLenum glCheckFramebufferStatus(GLenum target)
{
	static_cast<void>(target);
	const XenosSurface* surface = GetFramebufferSurface(_boundFramebuffer);
	return (surface != nullptr && surface->tiled ? GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_UNSUPPORTED);
}

#endif
