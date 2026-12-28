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

// Commands are handed over to the GPU after this many dwords
#define PUSH_KICK_SIZE 512

// The vertex arrays of the hardware the only used vertex format needs
#define ATTRIBUTE_POSITION 0
#define ATTRIBUTE_COLOR 3
#define ATTRIBUTE_TEXTURE0 9
#define VERTEX_SIZE (6 * sizeof(GLfloat))
// One command can draw only this many vertices, so more of them have to follow each other
#define MAX_VERTICES_PER_COMMAND 256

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

// Commands that were written, but the GPU doesn't know about them yet
static uint32_t* _pushBegin;
static uint32_t* _pushEnd;

static const GLubyte* _vertexMemory;	// All vertices have to be in it
static const GLubyte* _vertices;
static GLboolean _vertexArraysSet;

// Every pb_end() flushes the write-combining buffers of the memory controller and waits for it through uncached registers,
// which takes much longer than writing of the few commands pbgl has between two of them. So pbgl is built with these functions
// instead (see "Findpbgl.cmake") and the GPU gets more commands at once.

uint32_t* XboxGlPushBegin(void)
{
	if (_pushEnd == NULL) {
		_pushBegin = _pushEnd = pb_begin();
	}
	return _pushEnd;
}

static void FlushPush(void)
{
	if (_pushEnd != NULL) {
		uint32_t* const end = _pushEnd;
		_pushEnd = NULL;
		if (end != _pushBegin) {
			pb_end(end);
		}
	}
}

void XboxGlPushEnd(uint32_t* end)
{
	_pushEnd = end;
	if (end - _pushBegin >= PUSH_KICK_SIZE) {
		FlushPush();
	}
}

int XboxGlPushBusy(void)
{
	FlushPush();
	return pb_busy();
}

int XboxGlPushFinished(void)
{
	FlushPush();
	return pb_finished();
}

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
	// Otherwise the GPU would start with the rest of the frame only after the vertical blank
	FlushPush();
	pbgl_swap_buffers();
	memset(_usedTextures, 0, sizeof(_usedTextures));
	_vertexArraysSet = GL_FALSE;
}

void* XboxGlAllocVertexMemory(unsigned int size)
{
	void* const memory = pbgl_alloc(size);
	_vertexMemory = (const GLubyte*)memory;
	return memory;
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

	uint32_t* p = XboxGlPushBegin();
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
	XboxGlPushEnd(p);

	if (hasSurface) {
		pbgl.fb_width = tex->width;
		pbgl.fb_height = tex->height;
	} else {
		FlushPush();
		pb_target_back_buffer();
		p = XboxGlPushBegin();
		p = pb_push1(p, NV097_SET_CONTROL0, DEFAULT_CONTROL0);
		XboxGlPushEnd(p);
		pbgl.fb_width = pb_back_buffer_width();
		pbgl.fb_height = pb_back_buffer_height();
	}
	pbgl.state_dirty = pbgl.scissor.dirty = pbgl.view.dirty = GL_TRUE;
}

void XboxGlInterleavedArrays(GLenum format, GLsizei stride, const GLvoid* pointer)
{
	// It's the only format used by the backend
	if (format == GL_T2F_C4UB_V3F && (stride == 0 || stride == VERTEX_SIZE)) {
		_vertices = (const GLubyte*)pointer;
	}
}

static uint32_t* PushVertexArray(uint32_t* p, uint32_t attribute, uint32_t type, uint32_t size, uint32_t offset)
{
	p = pb_push1(p, NV097_SET_VERTEX_DATA_ARRAY_FORMAT + attribute * 4, type | (size << 4) | (VERTEX_SIZE << 8));
	return pb_push1(p, NV097_SET_VERTEX_DATA_ARRAY_OFFSET + attribute * 4, ((uint32_t)_vertexMemory + offset) & 0x03FFFFFF);
}

void XboxGlDrawArrays(GLenum mode, GLint first, GLsizei count)
{
	if (count <= 0) {
		return;
	}

	*GetBoundTextureUsage() = GL_TRUE;
	pbgl_state_flush();

	uint32_t* p = XboxGlPushBegin();
	if (!_vertexArraysSet) {
		// They cover the whole memory, so they stay the same for all draws
		_vertexArraysSet = GL_TRUE;
		p = PushVertexArray(p, ATTRIBUTE_TEXTURE0, NV097_SET_VERTEX_DATA_ARRAY_FORMAT_TYPE_F, 2, 0);
		p = PushVertexArray(p, ATTRIBUTE_COLOR, NV097_SET_VERTEX_DATA_ARRAY_FORMAT_TYPE_UB_OGL, 4, 2 * sizeof(GLfloat));
		p = PushVertexArray(p, ATTRIBUTE_POSITION, NV097_SET_VERTEX_DATA_ARRAY_FORMAT_TYPE_F, 3, 3 * sizeof(GLfloat));
	}
	// The GPU could have already read the beginning of these vertices together with the previous ones
	p = pb_push1(p, NV097_BREAK_VERTEX_BUFFER_CACHE, 0);
	// Types of primitives are the same as in OpenGL, but zero is the end
	p = pb_push1(p, NV097_SET_BEGIN_END, mode + 1);
	uint32_t start = (uint32_t)(_vertices - _vertexMemory) / VERTEX_SIZE + first;
	pb_push(p++, 0x40000000 | NV097_DRAW_ARRAYS, (count + MAX_VERTICES_PER_COMMAND - 1) / MAX_VERTICES_PER_COMMAND);
	while (count > 0) {
		const uint32_t batch = (count < MAX_VERTICES_PER_COMMAND ? count : MAX_VERTICES_PER_COMMAND);
		*p++ = ((batch - 1) << 24) | start;
		start += batch;
		count -= batch;
	}
	p = pb_push1(p, NV097_SET_BEGIN_END, NV097_SET_BEGIN_END_OP_END);
	XboxGlPushEnd(p);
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

	uint32_t* p = XboxGlPushBegin();
	p = pb_push1(p, NV097_SET_CLEAR_RECT_HORIZONTAL, left | ((right - 1) << 16));
	p = pb_push1(p, NV097_SET_CLEAR_RECT_VERTICAL, top | ((bottom - 1) << 16));
	XboxGlPushEnd(p);
	glClear(mask);
}

void XboxGlTexParameteri(GLenum target, GLenum name, GLint value)
{
	texture_t* const tex = pbgl.tex[pbgl.active_tex_sv].tex;
	// It's set with every change of the texture, and pbgl would send everything about the texture to the GPU again
	if (tex != NULL && ((name == GL_TEXTURE_MIN_FILTER && tex->gl.min_filter == (GLenum)value) ||
			(name == GL_TEXTURE_MAG_FILTER && tex->gl.mag_filter == (GLenum)value) ||
			(name == GL_TEXTURE_WRAP_S && tex->gl.wrap_s == (GLenum)value) ||
			(name == GL_TEXTURE_WRAP_T && tex->gl.wrap_t == (GLenum)value))) {
		return;
	}

	glTexParameteri(target, name, value);

	// pbgl has just set the format again
	if (tex != NULL && tex->gl.type == RENDER_TARGET_TYPE) {
		SetRenderTargetFormat(tex);
	}
}

void XboxGlBindTexture(GLenum target, GLuint name)
{
	const texture_t* const previous = pbgl.tex[pbgl.active_tex_sv].tex;
	const GLenum previousFormat = (previous != NULL ? previous->gl.baseformat : 0);
	const GLboolean texEnvChanged = pbgl.texenv_dirty;
	_boundTexture = name;
	glBindTexture(target, name);

	// The texture environment depends only on the format of the texture
	const texture_t* const tex = pbgl.tex[pbgl.active_tex_sv].tex;
	if (previousFormat != 0 && tex != NULL && tex->allocated && tex->gl.baseformat == previousFormat) {
		pbgl.texenv_dirty = texEnvChanged;
	}
}

// Spreads bits of the value to the bits set in the mask
static uint32_t DepositBits(uint32_t value, uint32_t mask)
{
	uint32_t result = 0;
	for (uint32_t bit = 1; mask != 0; bit <<= 1) {
		if (value & bit) {
			result |= mask & (0 - mask);
		}
		mask &= mask - 1;
	}
	return result;
}

// pbgl does it byte by byte and works out the address of every one of them. Textures are in write-combined memory, so it's
// also important to write whole 32 bytes at once, which are 4x2 texels.
static void CopyToSwizzledTexture(const texture_t* texture, GLuint x, GLuint y, GLuint width, GLuint height, const uint32_t* src)
{
	const GLuint pitch = width;
	uint32_t* const dst = (uint32_t*)texture->mips[0].data;
	uint32_t maskX = 0, maskY = 0;
	for (uint32_t size = 1, bit = 1; size < texture->width || size < texture->height; size <<= 1) {
		if (size < texture->width) {
			maskX |= bit;
			bit <<= 1;
		}
		if (size < texture->height) {
			maskY |= bit;
			bit <<= 1;
		}
	}

	if (texture->width >= 4 && texture->height >= 2 && ((x | width) & 3) == 0 && ((y | height) & 1) == 0) {
		maskX &= ~7;
		maskY &= ~7;
		const uint32_t firstX = DepositBits(x >> 2, maskX);
		uint32_t offsetY = DepositBits(y >> 1, maskY);
		for (GLuint i = 0; i < height; i += 2) {
			const uint32_t* row0 = src + i * pitch;
			const uint32_t* row1 = row0 + pitch;
			uint32_t offsetX = firstX;
			for (GLuint j = 0; j < width; j += 4) {
				uint32_t* const block = dst + (offsetX | offsetY);
				block[0] = row0[0];
				block[1] = row0[1];
				block[2] = row1[0];
				block[3] = row1[1];
				block[4] = row0[2];
				block[5] = row0[3];
				block[6] = row1[2];
				block[7] = row1[3];
				row0 += 4;
				row1 += 4;
				offsetX = (offsetX - maskX) & maskX;
			}
			offsetY = (offsetY - maskY) & maskY;
		}
	} else {
		const uint32_t firstX = DepositBits(x, maskX);
		uint32_t offsetY = DepositBits(y, maskY);
		for (GLuint i = 0; i < height; i++) {
			uint32_t offsetX = firstX;
			for (GLuint j = 0; j < width; j++) {
				dst[offsetX | offsetY] = *src++;
				offsetX = (offsetX - maskX) & maskX;
			}
			offsetY = (offsetY - maskY) & maskY;
		}
	}
}

void XboxGlTexImage2D(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid* pixels)
{
	// pbgl keeps the memory of the texture if its size and format are the same
	WaitForBoundTexture();
	glTexImage2D(target, level, internalFormat, width, height, border, format, type, NULL);
	if (pixels != NULL) {
		XboxGlTexSubImage2D(target, level, 0, 0, width, height, format, type, pixels);
	}
}

void XboxGlTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid* pixels)
{
	WaitForBoundTexture();

	const texture_t* const tex = pbgl.tex[pbgl.active_tex_sv].tex;
	if (tex != NULL && tex->allocated && tex->gl.type != RENDER_TARGET_TYPE && tex->gl.baseformat == GL_RGBA && tex->bytespp == 4 &&
			level == 0 && format == GL_RGBA && type == GL_UNSIGNED_BYTE && pixels != NULL && x >= 0 && y >= 0 &&
			width > 0 && height > 0 && x + width <= (GLint)tex->width && y + height <= (GLint)tex->height) {
		CopyToSwizzledTexture(tex, x, y, width, height, (const uint32_t*)pixels);
		return;
	}
	glTexSubImage2D(target, level, x, y, width, height, format, type, pixels);
}

#endif
