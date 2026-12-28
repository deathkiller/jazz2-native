#if defined(DEATH_TARGET_XBOX) && defined(WITH_RHI_LEGACYGL)

#define XBOX_GL_NO_OVERRIDES
#include "XboxGl.h"

#include <pbkit/pbkit.h>
#include <pbgl.h>

// The internal state of pbgl, there is no other way to tell it that the surface has been changed
#include <types.h>
#include <texture.h>
#include <state.h>

#include <string.h>

#if !defined(GL_FRAMEBUFFER)
#	define GL_FRAMEBUFFER 0x8D40
#endif
#if !defined(GL_COLOR_ATTACHMENT0)
#	define GL_COLOR_ATTACHMENT0 0x8CE0
#endif
#if !defined(GL_FRAMEBUFFER_COMPLETE)
#	define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif
#if !defined(GL_FRAMEBUFFER_UNSUPPORTED)
#	define GL_FRAMEBUFFER_UNSUPPORTED 0x8CDD
#endif

// The GPU can't render to A8B8G8R8, which is what pbgl uses for GL_RGBA. Such textures are marked by this type.
#define RENDER_TARGET_TYPE 0x8367	// GL_UNSIGNED_INT_8_8_8_8_REV

#define MAX_FRAMEBUFFERS 32
// pbgl keeps pointers to its textures, but it moves them when it needs more of them, so create enough of them at once
#define RESERVED_TEXTURES 2048
// A frame has to fit into it, because it's filled from the beginning only after a buffer swap
#define PUSH_BUFFER_SIZE (1024 * 1024)

// Handle of the DMA object that covers the whole memory, it's created by pbkit
#define DMA_WHOLE_MEMORY 3

// The same bits pbgl sets in pbgl.c
#define DEFAULT_CONTROL0 (NV097_SET_CONTROL0_TEXTURE_PERSPECTIVE_ENABLE | NV097_SET_CONTROL0_STENCIL_WRITE_ENABLE)

typedef struct {
	GLboolean used;
	GLuint texture;
} Framebuffer;

static Framebuffer _framebuffers[MAX_FRAMEBUFFERS];	// The first one is the screen
static GLuint _boundFramebuffer;
static GLuint _boundTexture;
// Textures the GPU could still need, because something was drawn with them since the last time it had nothing to do. The
// first one stands for all that are out of range.
static GLboolean _usedTextures[RESERVED_TEXTURES];

static GLboolean* GetBoundTextureUsage(void)
{
	return &_usedTextures[_boundTexture < RESERVED_TEXTURES ? _boundTexture : 0];
}

static void WaitForBoundTexture(void)
{
	if (*GetBoundTextureUsage()) {
		// An upload overwrites the texture immediately, but the GPU could still need the previous content
		glFinish();
		memset(_usedTextures, 0, sizeof(_usedTextures));
	}
}

static GLuint Log2(GLuint value)
{
	GLuint result = 0;
	while (value > 1) {
		value >>= 1;
		result++;
	}
	return result;
}

static texture_t* GetTexture(GLuint name)
{
	texture_t* const previous = pbgl.tex[pbgl.active_tex_sv].tex;
	glBindTexture(GL_TEXTURE_2D, name);
	texture_t* const texture = pbgl.tex[pbgl.active_tex_sv].tex;

	// There is no way to get name of the previous one, but it only needs to be marked again as it was
	if (previous != texture) {
		if (texture != NULL) {
			texture->bound = GL_FALSE;
		}
		if (previous != NULL) {
			previous->bound = GL_TRUE;
		}
		pbgl.tex[pbgl.active_tex_sv].tex = previous;
		pbgl.tex[pbgl.active_tex_sv].enabled = (previous != NULL);
	}
	return texture;
}

static void SetRenderTargetFormat(texture_t* texture)
{
	texture->gl.type = RENDER_TARGET_TYPE;
	texture->nv.format = (texture->nv.format & ~NV097_SET_TEXTURE_FORMAT_COLOR) |
		(NV097_SET_TEXTURE_FORMAT_COLOR_SZ_A8R8G8B8 << 8);
}

int XboxGlInitialize(int swapInterval)
{
	static GLuint names[RESERVED_TEXTURES];

	pb_size(PUSH_BUFFER_SIZE);

	const int result = pbgl_init(GL_TRUE);
	if (result != 0) {
		return result;
	}
	pbgl_set_swap_interval(swapInterval);

	glGenTextures(RESERVED_TEXTURES, names);
	glDeleteTextures(RESERVED_TEXTURES, names);
	return 0;
}

void XboxGlSwapBuffers(void)
{
	XboxGlBindFramebuffer(GL_FRAMEBUFFER, 0);
	pbgl_swap_buffers();
	memset(_usedTextures, 0, sizeof(_usedTextures));
}

void* XboxGlAllocVertexMemory(unsigned int size)
{
	return pbgl_alloc(size);
}

void XboxGlGenFramebuffers(GLsizei count, GLuint* names)
{
	GLuint next = 1;
	for (GLsizei i = 0; i < count; i++) {
		while (next < MAX_FRAMEBUFFERS && _framebuffers[next].used) {
			next++;
		}
		if (next >= MAX_FRAMEBUFFERS) {
			names[i] = 0;
			continue;
		}
		_framebuffers[next].used = GL_TRUE;
		_framebuffers[next].texture = 0;
		names[i] = next;
	}
}

void XboxGlDeleteFramebuffers(GLsizei count, const GLuint* names)
{
	for (GLsizei i = 0; i < count; i++) {
		if (names[i] == 0 || names[i] >= MAX_FRAMEBUFFERS) {
			continue;
		}
		if (_boundFramebuffer == names[i]) {
			XboxGlBindFramebuffer(GL_FRAMEBUFFER, 0);
		}
		_framebuffers[names[i]].used = GL_FALSE;
		_framebuffers[names[i]].texture = 0;
	}
}

void XboxGlFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textureTarget, GLuint texture, GLint level)
{
	(void)target; (void)textureTarget; (void)level;

	if (_boundFramebuffer == 0 || attachment != GL_COLOR_ATTACHMENT0) {
		return;
	}

	_framebuffers[_boundFramebuffer].texture = texture;
	texture_t* const tex = (texture != 0 ? GetTexture(texture) : NULL);
	if (tex != NULL && tex->allocated && tex->gl.baseformat == GL_RGBA && tex->bytespp == 4) {
		SetRenderTargetFormat(tex);
	}
}

GLenum XboxGlCheckFramebufferStatus(GLenum target)
{
	(void)target;

	if (_boundFramebuffer == 0) {
		return GL_FRAMEBUFFER_COMPLETE;
	}
	const GLuint name = _framebuffers[_boundFramebuffer].texture;
	const texture_t* const tex = (name != 0 ? GetTexture(name) : NULL);
	// The pitch has to be a multiple of 64 bytes, also for swizzled surfaces
	return (tex != NULL && tex->allocated && tex->gl.type == RENDER_TARGET_TYPE && tex->width >= 16
		? GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_UNSUPPORTED);
}

void XboxGlBindFramebuffer(GLenum target, GLuint name)
{
	(void)target;

	if (name >= MAX_FRAMEBUFFERS || !(name == 0 || _framebuffers[name].used)) {
		return;
	}

	const texture_t* const tex = (name != 0 && _framebuffers[name].texture != 0
		? GetTexture(_framebuffers[name].texture) : NULL);
	const GLboolean hasSurface = (tex != NULL && tex->allocated && tex->gl.type == RENDER_TARGET_TYPE);
	if (_boundFramebuffer == name && !hasSurface) {
		return;
	}
	_boundFramebuffer = name;

	if (name != 0 && !hasSurface) {
		// It's bound only to attach a texture to it
		return;
	}

	uint32_t* p = pb_begin();
	// Everything has to be written before it's used as a texture, and the other way around
	p = pb_push1(p, NV097_WAIT_FOR_IDLE, 0);
	if (hasSurface) {
		const GLuint pitch = tex->width * 4;
		p = pb_push1(p, NV097_SET_CONTEXT_DMA_COLOR, DMA_WHOLE_MEMORY);
		p = pb_push1(p, NV097_SET_SURFACE_CLIP_HORIZONTAL, tex->width << 16);
		p = pb_push1(p, NV097_SET_SURFACE_CLIP_VERTICAL, tex->height << 16);
		p = pb_push1(p, NV097_SET_SURFACE_FORMAT, NV097_SET_SURFACE_FORMAT_COLOR_LE_A8R8G8B8 |
			(NV097_SET_SURFACE_FORMAT_ZETA_Z24S8 << 4) | (NV097_SET_SURFACE_FORMAT_TYPE_SWIZZLE << 8) |
			(Log2(tex->width) << 16) | (Log2(tex->height) << 24));
		p = pb_push1(p, NV097_SET_SURFACE_PITCH, pitch | (pitch << 16));
		p = pb_push1(p, NV097_SET_SURFACE_COLOR_OFFSET, tex->nv.addr);
	}
	pb_end(p);

	if (hasSurface) {
		pbgl.fb_width = tex->width;
		pbgl.fb_height = tex->height;
	} else {
		pb_target_back_buffer();
		p = pb_begin();
		p = pb_push1(p, NV097_SET_CONTROL0, DEFAULT_CONTROL0);
		pb_end(p);
		pbgl.fb_width = pb_back_buffer_width();
		pbgl.fb_height = pb_back_buffer_height();
	}
	pbgl.state_dirty = pbgl.scissor.dirty = pbgl.view.dirty = GL_TRUE;
}

void XboxGlInterleavedArrays(GLenum format, GLsizei stride, const GLvoid* pointer)
{
	// It's the only format used by the backend
	if (format != GL_T2F_C4UB_V3F) {
		return;
	}
	if (stride == 0) {
		stride = 6 * sizeof(GLfloat);
	}

	const GLubyte* const base = (const GLubyte*)pointer;
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	// If it's already enabled, pbgl writes behind its list of arrays instead, which is where it has the flags of the first
	// texture unit. Texturing couldn't be disabled then and everything without a texture was drawn with the last one.
	if (!pbgl.tex[pbgl.active_tex_cl].varray.enabled) {
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	}
	glTexCoordPointer(2, GL_FLOAT, stride, base);
	glColorPointer(4, GL_UNSIGNED_BYTE, stride, base + 2 * sizeof(GLfloat));
	glVertexPointer(3, GL_FLOAT, stride, base + 3 * sizeof(GLfloat));
}

void XboxGlDrawArrays(GLenum mode, GLint first, GLsizei count)
{
	*GetBoundTextureUsage() = GL_TRUE;
	glDrawArrays(mode, first, count);
}

void XboxGlBegin(GLenum mode)
{
	*GetBoundTextureUsage() = GL_TRUE;
	glBegin(mode);
}

// The surfaces of the GPU begin at the top, so pbgl flips everything. A texture begins at the bottom in OpenGL, which
// is its first row in the memory, so nothing can be flipped if it's the render target.

void XboxGlViewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
	if (_boundFramebuffer == 0) {
		glViewport(x, y, width, height);
		return;
	}

	pbgl.view.x = x;
	pbgl.view.y = y + height;
	pbgl.view.w = width;
	pbgl.view.h = -height;
	pbgl.state_dirty = pbgl.view.dirty = GL_TRUE;
}

void XboxGlScissor(GLint x, GLint y, GLsizei width, GLsizei height)
{
	if (width <= 0 || height <= 0) {
		// The last pixel can't be before the first one, so move it outside of the surface instead
		x = pbgl.fb_width;
		width = 1;
		y = 0;
		height = 1;
	}
	if (_boundFramebuffer != 0) {
		y = (GLint)pbgl.fb_height - y - height;
	}
	glScissor(x, y, width, height);
}

void XboxGlClear(GLbitfield mask)
{
	GLint left = 0, top = 0, right = pbgl.fb_width, bottom = pbgl.fb_height;
	if (pbgl.flags.scissor_test) {
		const GLint scissorTop = (GLint)pbgl.fb_height - pbgl.scissor.y - pbgl.scissor.h;
		left = (pbgl.scissor.x > 0 ? pbgl.scissor.x : 0);
		top = (scissorTop > 0 ? scissorTop : 0);
		if (right > pbgl.scissor.x + pbgl.scissor.w) {
			right = pbgl.scissor.x + pbgl.scissor.w;
		}
		if (bottom > scissorTop + pbgl.scissor.h) {
			bottom = scissorTop + pbgl.scissor.h;
		}
	}
	if (left >= right || top >= bottom) {
		return;
	}

	uint32_t* p = pb_begin();
	p = pb_push1(p, NV097_SET_CLEAR_RECT_HORIZONTAL, left | ((right - 1) << 16));
	p = pb_push1(p, NV097_SET_CLEAR_RECT_VERTICAL, top | ((bottom - 1) << 16));
	pb_end(p);
	glClear(mask);
}

void XboxGlTexParameteri(GLenum target, GLenum name, GLint value)
{
	glTexParameteri(target, name, value);

	// pbgl has just set the format again
	texture_t* const tex = pbgl.tex[pbgl.active_tex_sv].tex;
	if (tex != NULL && tex->gl.type == RENDER_TARGET_TYPE) {
		SetRenderTargetFormat(tex);
	}
}

void XboxGlBindTexture(GLenum target, GLuint name)
{
	_boundTexture = name;
	glBindTexture(target, name);
}

void XboxGlTexImage2D(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid* pixels)
{
	// pbgl keeps the memory of the texture if its size and format are the same
	WaitForBoundTexture();
	glTexImage2D(target, level, internalFormat, width, height, border, format, type, pixels);
}

void XboxGlTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid* pixels)
{
	WaitForBoundTexture();
	glTexSubImage2D(target, level, x, y, width, height, format, type, pixels);
}

#endif
